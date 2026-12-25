"""Kits made from the graph view: a group of tables compiled as one row for another instance, planted, handed over, taken
back (include/kit_records.h). The house does each step itself through its hook; this only asks it, and runs the row
builder in between, outside the house's ticks. From the house's own machine only, like every other change.

    POST /api/graph/kit  {"do": "links"}                                   the links a kit can be planted for
                         {"do": "make", "canvas": n, "tables": [t], "link": id, "form": "whole"}   one table carried whole with
                                                                          the canvas it holds: nothing is compiled together,
                                                                          and rows with no history are given one first
                         {"do": "make", "canvas": n, "tables": [..][, "link": id]}   no link: a kit whose place is this instance,
                                                                                    its table laid beside the group in its own canvas
                         {"do": "hand" | "back" | "lift" | "clear" | "forget", "kit": "<16 hex>"[, "link": id]}
                                                                          a kit handed over comes home by itself when one of its
                                                                          roots loses its link; "stay": true with "hand" leaves it
                         {"do": "duty", "kit": "<16 hex>", "link": id, "tables": [[canvas, table], ..]}
                                                                          for a kit carried whole that is laid and not handed
                                                                          over (docs/TWIN_DUTY.md): the tables the other
                                                                          instance is to run, a table that holds a canvas
                                                                          standing for all under it; the rest of the kit
                                                                          stands stopped there. None: all of it does.
                         {"do": "settle", "kit": "<16 hex>", "link": id}   once the other instance has answered, the tables it
                                                                          runs are stopped here; "settled": false until then
                         {"do": "copy", "name": "..", "child": true, "as_built": true}   a copy of the whole house as a process of its
                                                                          own beside it (nodus_headless_copy_instance), its
                                                                          fixed ports moved; not a child: only written, with
                                                                          what starts it in its folder
                         {"do": "copies"}                                  how far each copy has got
                         {"do": "fuse"[, "tables": [[canvas, table], ..]][, "force": true][, "fit": true]}   those tables, or every one there
                                                                          is, compiled into one row and put in their place;
                                                                          table -1: all from that canvas down. "fit" leaves out
                                                                          what cannot be in it, "force" takes tables whose run
                                                                          settings differ
                         {"do": "unfuse", "table": [canvas, table]}        taken apart again
                         {"do": "fused"}                                   the tables that stand for others now
                         {"do": "itself"[, "on": true | false[, "set": {"slack": 5}]]}   the house fuses itself, all it can and one
                                                                          group after another, and keeps what is no worse
                                                                          (fuse_keeper.cpp, whose numbers "set" changes);
                                                                          without "on" only how that stands
                         {"do": "state"}                                   the build in hand
"""
from __future__ import annotations

import json
import re
import struct
import subprocess
import threading

import house_graph
import house_rows

KIT, COPY, FUSE = 21, 23, 24  # canvas_hook.h Op::Kit, Op::CopyInstance, Op::FuseGroup
COPIES = house_rows.REPO.parent / "studio-game" / "copies"
LINK = re.compile(r"[A-Za-z0-9_.\-]{1,64}")
NAME = re.compile(r"[0-9a-f]{16}")
Refused = house_rows.Refused


NO_HISTORY = ": the row has no version record"


class Kits:
    """One kit is built at a time."""
    def __init__(self, port=house_graph.PolicyPort, builder=house_rows.BUILDER, repo=house_rows.REPO):
        self.port, self.builder, self.repo = port, builder, repo
        self.lock = threading.Lock()
        self.job = {"state": "none"}

    def ask(self, step, text, data=b"", canvas=0):
        with self.port() as house:
            status, value, said = house.ask(KIT, text.encode(), data, a=canvas, b=step)
        return status, value, said.decode("utf-8", "replace")

    def links(self):
        status, _, said = self.ask(5, "")
        if status < 0:
            raise Refused(502, "The house could not say")
        return {"links": [dict(zip(("link", "hub"), line.split(" ", 1))) for line in said.splitlines() if line]}

    def make_whole(self, canvas, tables, link):
        """One table carried whole with its canvas. The house packs each row's source from its history; a row that has none
        (built before histories were kept) is given one from its source as it is, as the row editor does, and it is asked again."""
        if type(canvas) is not int or canvas < 0 or not isinstance(tables, list) or len(tables) != 1 or type(tables[0]) is not int or tables[0] < 0:
            raise Refused(400, "Name a canvas and the one table that holds the canvas to carry")
        if not isinstance(link, str) or not LINK.fullmatch(link):
            raise Refused(400, "Name the link to plant it for")
        with self.lock:
            if self.job["state"] == "building":
                raise Refused(409, "Another kit is being built")
            self.job = job = {"state": "building", "tables": 1, "link": link, "form": "whole"}
        data = struct.pack("<i", tables[0])

        def work():
            end = {"state": "failed", "why": "It stopped"}
            try:
                rows, adopted = house_rows.Rows(self.port, self.builder), []
                for _ in range(200):
                    status, _, name = self.ask(6, "\n".join((str(self.repo), link)), data, canvas)
                    if status >= 0 and NAME.fullmatch(name):
                        end = {"state": "planted", "kit": name, "link": link, "form": "whole", "adopted": adopted}
                        return
                    # The house names the rows that lack a history together, as many as one answer holds.
                    named = name[:-len(NO_HISTORY)].split(", ") if name.endswith(NO_HISTORY) else []
                    fresh = [row for row in named if row and row not in adopted]
                    if not fresh:
                        end["why"] = name or "The house would not plant it"
                        return
                    for row in fresh:
                        rows.adopt(row)
                        adopted.append(row)
                        self.job = dict(job, adopted=list(adopted))
                end["why"] = "Too many of its rows have no history"
            except house_rows.Refused as error:
                end["why"] = str(error)
            except (OSError, ValueError, subprocess.SubprocessError) as error:
                end["why"] = str(error)
            finally:
                self.job = end
        threading.Thread(target=work, daemon=True).start()
        return job

    def make(self, canvas, tables, link):
        # `canvas` is the group's place in the house's reading of its graph (0 the top one; a canvas held by a canvas row has
        # its own number), as the page's tables carry it. Handing over, taking back and lifting need none: the kit knows it.
        if type(canvas) is not int or canvas < 0 or not isinstance(tables, list) or not 2 <= len(tables) <= 256 or any(type(t) is not int or t < 0 for t in tables):
            raise Refused(400, "Name a canvas and two or more of its tables")
        link = link or ""         # none: the kit's place is this instance
        if not isinstance(link, str) or (link and not LINK.fullmatch(link)):
            raise Refused(400, "Name the link to plant it for, or none for a kit of this instance")
        with self.lock:
            if self.job["state"] == "building":
                raise Refused(409, "Another kit is being built")
            self.job = job = {"state": "building", "tables": len(tables), "link": link}
        data = struct.pack(f"<{len(tables)}i", *tables)

        def work():
            end = {"state": "failed", "why": "The builder stopped"}
            try:
                status, _, source = self.ask(0, str(self.repo), data, canvas)
                if status != 1:
                    end["why"] = source or "The house would not write these tables as one row"
                    return
                library, why = self.compile(source, "kit for " + (link or "this instance"))
                if not library:
                    end["why"] = why
                    return
                status, _, name = self.ask(1, "\n".join((str(self.repo), library, link)), data, canvas)
                end = {"state": "planted", "kit": name, "link": link} if status >= 0 and NAME.fullmatch(name) else {"state": "failed", "why": name or "The house would not plant it"}
            except (OSError, ValueError, subprocess.SubprocessError) as error:
                end["why"] = str(error)
            finally:
                self.job = end
        threading.Thread(target=work, daemon=True).start()
        return job

    def fuse(self, tables, force, fit):
        """Tables compiled into one row where they are. The house writes the source, the builder compiles it outside the
        house's ticks, and the house puts the row in their place with everything standing still for that one moment."""
        if not isinstance(tables, list) or len(tables) > 8000 or any(
                not isinstance(t, list) or len(t) != 2 or any(type(v) is not int or v < -1 for v in t) or t[0] < 0 for t in tables):
            raise Refused(400, "Name the tables as [canvas, table] pairs, or none for every one")
        with self.lock:
            if self.job["state"] == "building":
                raise Refused(409, "Another kit is being built")
            self.job = job = {"state": "building", "form": "fused", "tables": len(tables)}
        data, flags = b"".join(struct.pack("<ii", *t) for t in tables), (1 if force else 0) | (2 if fit else 0)

        def ask(step, text):
            with self.port() as house:
                if getattr(house, "connection", None):
                    house.connection.settimeout(300)        # its sources are compared with their history: Git takes a while
                status, value, said = house.ask(FUSE, text.encode(), data, a=flags, b=step)
            return status, value, said.decode("utf-8", "replace")

        def work():
            end = {"state": "failed", "form": "fused", "why": "The builder stopped"}
            try:
                status, count, said_ = ask(0, str(self.repo))
                if status != 1:
                    end["why"] = said_ or "The house would not write these tables as one row"
                    return
                source, what, *left = said_.split("\n")
                self.job = dict(job, tables=count, what=what, left=left)
                library, why = self.compile(source, "tables fused in place", "--fits")
                while not library and why.startswith("as built "):      # rows whose source does not go with the rest are called as built
                    status, count, said_ = ask(0, str(self.repo))
                    if status != 1:
                        break
                    source, what, *left = said_.split("\n")
                    self.job = dict(job, tables=count, what=what, left=left)
                    library, why = self.compile(source, "tables fused in place", "--fits")
                if not library:
                    end = dict(end, why=why, what=what, left=left)
                    return
                status, table, said_ = ask(1, "\n".join((str(self.repo), library)))
                if status != 1:
                    end = dict(end, why=said_ or "The house would not lay it", what=what, left=left)
                    return
                canvas, _, done = said_.partition("\n")
                end = {"state": "fused", "form": "fused", "table": [int(canvas), table], "tables": count, "what": what, "left": left, "said": done}
            except (OSError, ValueError, subprocess.SubprocessError) as error:
                end["why"] = str(error)
            finally:
                self.job = end
        threading.Thread(target=work, daemon=True).start()
        return job

    def compile(self, source, note, *how):
        """(library, why): one is empty."""
        done = subprocess.run([str(self.builder), source, "--note=" + note, *how], capture_output=True, text=True, encoding="utf-8",
                              errors="replace", cwd=self.repo, timeout=3600, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        said = dict(line.split(" ", 1) for line in done.stdout.splitlines() if " " in line and line.split(" ", 1)[0] in ("row", "library", "version"))
        if not done.returncode and said.get("library"):
            return said["library"], ""
        lines = (done.stdout + "\n" + done.stderr).splitlines()
        if done.returncode == 3 and (said_ := [line for line in lines if line.startswith("as built ")]):
            return "", said_[-1]
        errors = list(dict.fromkeys(line.strip() for line in lines if re.search(r"\berror\b", line, re.I)))
        return "", "\n".join((errors or lines[-20:])[:40])[:8000] or "The build gave no reason"

    def itself(self, on=None, change=None):
        # Turned on again it keeps what it was set to, and which groups were no gain.
        text = ""
        if on:
            before = self.itself()["settings"]
            change = {str(k): int(v) for k, v in (change or {}).items()}
            if unknown := [k for k in change if k not in dict(before) or not dict(before)[k].lstrip("-").isdigit()]:
                raise Refused(400, f"It has no number called {unknown[0]}")
            before = [(k, change.get(k, v)) for k, v in before]
            text = "nodus fuse keeper 1\n" + "".join(f"{k} {v}\n" for k, v in before if k not in ("repo", "builder", "now")) + \
                f"repo {self.repo.as_posix()}\nbuilder {self.builder.as_posix()}\n"
        with self.port() as house:
            status, value, said = house.ask(FUSE, text.encode(), a=-1 if on is None else int(on), b=5)
        said = said.decode("utf-8", "replace")
        if status != 1:
            raise Refused(409, said or "The house refused")
        settings = [tuple(line.split(" ", 1)) for line in said.splitlines()[1:] if " " in line]
        return {"on": value == 1, "now": dict(settings).get("now", ""), "settings": settings}

    def unfuse(self, table):
        if not isinstance(table, list) or len(table) != 2 or any(type(v) is not int or v < 0 for v in table):
            raise Refused(400, "Name the table as [canvas, table]")
        with self.port() as house:
            status, _, said = house.ask(FUSE, b"", struct.pack("<ii", *table), b=2)
        if status != 1:
            raise Refused(409, said.decode("utf-8", "replace") or "The house refused")
        return {"done": "unfuse", "table": table}

    def fused(self):
        with self.port() as house:
            status, _, said = house.ask(FUSE, b"", b=3)
        if status < 0:
            raise Refused(502, "The house could not say")
        rows = [line.split(" ", 3) for line in said.decode("utf-8", "replace").splitlines()]
        return {"fused": [{"table": [int(r[0]), int(r[1])], "tables": int(r[2]), "name": r[3]} for r in rows]}

    def hand(self, what, link, kit, stay=False):
        if not isinstance(kit, str) or not NAME.fullmatch(kit) or (link and (not isinstance(link, str) or not LINK.fullmatch(link))):
            raise Refused(400, "Name the kit")
        # A kit's key is its own; without the link it was planted for, each link that could hold it is asked, then this instance's own.
        said = "No link holds that kit"
        for each in [link] if link else [found["link"] for found in self.links()["links"]] + [""]:
            status, value, said = self.ask({"hand": 7 if stay else 2, "back": 3, "lift": 4, "forget": 8, "clear": 9}[what], each, struct.pack("<Q", int(kit, 16)))
            if status == 1:
                done = {"done": what, "kit": kit, "link": each}
                if value == 2:      # its cables are not empty: the house waits for them and changes hands then, or refuses after a while
                    done["waiting"] = said
                return done
            if said != "no such kit":
                break
        raise Refused(409, said or "The house refused")

    def copy(self, name, child, as_built):
        if not isinstance(name, str) or not re.fullmatch(r"[A-Za-z0-9_\-]{1,40}", name):
            raise Refused(400, "Give the copy a name of letters, digits, - and _")
        host = self.builder.with_name(self.builder.name.replace("nodus_row_build", "frontend_shell"))
        text = "\n".join((name, (COPIES / name).as_posix(), str(self.repo), str(self.builder), str(host)))
        with self.port() as house:
            status, _, said = house.ask(COPY, text.encode(), a=1 if child else 0, b=1 if as_built else 0)
        if status != 1:
            raise Refused(409, said.decode("utf-8", "replace") or "The house refused")
        return {"done": "copy", "name": name, "folder": (COPIES / name).as_posix()}

    def copies(self):
        with self.port() as house:
            status, _, said = house.ask(COPY, b"", a=-1, b=0)
        if status < 0:
            raise Refused(502, "The house could not say")
        keys = ("name", "stage", "libraries", "done", "built", "child", "pid", "port", "seen", "why")
        rows = [line.split(" ", 9) for line in said.decode("utf-8", "replace").splitlines()]
        return {"copies": [{k: v if k in ("name", "why") else int(v) for k, v in zip(keys, row)} for row in rows]}

    def duty(self, link, kit, tables):
        if not isinstance(kit, str) or not NAME.fullmatch(kit) or not isinstance(link, str) or not LINK.fullmatch(link):
            raise Refused(400, "Name the kit and its link")
        if not isinstance(tables, list) or len(tables) > 8000 or any(
                not isinstance(t, list) or len(t) != 2 or any(type(v) is not int or v < 0 for v in t) for t in tables):
            raise Refused(400, "Name the tables as [canvas, table] pairs")
        data = struct.pack("<Q", int(kit, 16)) + b"".join(struct.pack("<ii", *t) for t in tables)
        status, value, said = self.ask(10, link, data)
        if status != 1:
            raise Refused(409, said or "The house refused")
        return {"done": "duty", "kit": kit, "link": link, "change": value, "said": said}

    def settle(self, link, kit):
        if not isinstance(kit, str) or not NAME.fullmatch(kit) or not isinstance(link, str) or not LINK.fullmatch(link):
            raise Refused(400, "Name the kit and its link")
        status, value, said = self.ask(11, link, struct.pack("<Q", int(kit, 16)))
        if status != 1:
            raise Refused(409, said or "The house refused")
        return {"done": "settle", "kit": kit, "link": link, "settled": value == 1, "said": said}

    def do(self, body):
        what = body.get("do")
        if what == "links":
            return self.links()
        if what == "make":
            if body.get("form") == "whole":
                return self.make_whole(body.get("canvas"), body.get("tables"), body.get("link"))
            return self.make(body.get("canvas"), body.get("tables"), body.get("link"))
        if what in ("hand", "back", "lift", "forget", "clear"):
            return self.hand(what, body.get("link"), body.get("kit"), body.get("stay") is True)
        if what == "copy":
            return self.copy(body.get("name"), body.get("child") is True, body.get("as_built") is True)
        if what == "fuse":
            return self.fuse(body.get("tables", []), body.get("force") is True, body.get("fit") is True)
        if what == "itself":
            if body.get("on") not in (None, True, False):
                raise Refused(400, "On, off, or neither to ask")
            return self.itself(body.get("on"), body.get("set"))
        if what == "unfuse":
            return self.unfuse(body.get("table"))
        if what == "fused":
            return self.fused()
        if what == "copies":
            return self.copies()
        if what == "duty":
            return self.duty(body.get("link"), body.get("kit"), body.get("tables"))
        if what == "settle":
            return self.settle(body.get("link"), body.get("kit"))
        if what == "state":
            return {"job": self.job}
        raise Refused(400, "Ask for links, to make, hand, back, lift, duty, settle, or for the state")


KITS = Kits()


def change(handler, inspector, kits=None):
    kits = kits or KITS
    if not house_graph.may_edit(handler, inspector):
        return handler.json(403, {"error": "Kits are made from the house's own machine"})
    if (handler.headers.get("Content-Type") or "").split(";")[0] != "application/json":
        return handler.json(415, {"error": "Use application/json"})
    try:
        size = int(handler.headers.get("Content-Length", ""))
        if not 0 < size <= 65536:
            raise ValueError
        body = json.loads(handler.rfile.read(size))
        if not isinstance(body, dict):
            raise ValueError
    except ValueError:
        return handler.json(400, {"error": "Use a JSON object"})
    return house_rows.answer(handler, lambda: kits.do(body))

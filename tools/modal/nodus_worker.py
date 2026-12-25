"""Nodus on Modal: a Linux x86-64 container that holds a built Nodus and runs it as a worker of another instance.

The image is a Linux Nodus host made the way every other one is: tools/build_service/provision_linux.sh (packages, vcpkg,
the triplet), then the source built as a worker host builds it (vcpkg toolchain, the machine's triplet, no Torch). The
source is this checkout's HEAD as git stores it, never the working files: what runs there is a commit, cloned from a Git
copy that holds that one commit and no history (a row build records each row's version in the checkout's Git).

Nothing is deployed. `modal run` builds the image when it is new, runs one function and stops the app and its container:

    modal run tools/modal/nodus_worker.py::tests
        link_udp_test, link_canvas_test, link_hub_test and kit_test inside the container. [--turing-root DIR] is where the
        UDP broker is; the hub test meets at one that runs in the container with a key made there. --kit-seconds 0: no kits.
    modal run tools/modal/nodus_worker.py::join --broker HOST:PORT --prefix NAME --key-file FILE [--rows-cable NAME]
                                                [--jobs-cable NAME] [--view NAME] [--seconds 120] [--gpu]
                                                [--turing-root DIR]
        A worker (frontend_shell --offscreen, as tools/linux/worker_host.sh starts one) whose hub link `home` meets the
        other instance at its UDP broker as the dialer of NAME. The other instance keeps the host side:
            --keep-link <id>:udp-host:HOST:PORT:NAME:<key file>
        and, for rows sent as source, a cable it offers on that hub (--hub-offer <id>:<cable>:udp:HOST:PORT), named here
        with --rows-cable <cable>. --jobs-cable <cable> is the same for compiled laws (worker_offer), for an image made
        with NODUS_MODAL_LAWS naming the folder of built laws. The worker lets the other instance look at its graph
        (--view-graph there). With --view NAME it also looks at the other instance's (--share-graph there), keeps it in
        a graph report of its own under NAME, and the run says what that report held. The run fails when a link asked
        for never links, a console action is refused, or --view saw nothing.
    modal run tools/modal/nodus_worker.py::row --source PATH
        One row of the checkout built by nodus_row_build in the container: everything the builder prints.
    modal run tools/modal/nodus_worker.py::gpu
        What a GPU container has: nvidia-smi, the Vulkan devices, the GL renderer.

The broker's key never leaves this machine. `join` reads it here and issues one rendezvous with it (turing
examples/meowdoku/link_broker.py `rendezvous`, what POST /api/link/rendezvous/<prefix> answers): a link id and a key
that open one meeting and expire in at most five minutes. Only that goes to the container, which opens its link with it
through its own console (ACTION link_udp). When that link closes the worker asks for the next one, `join` issues it here,
and the worker renews the same link with it (ACTION link_renew): the canvas, its tables and what was laid on them stay.
So a worker stays joined for as long as its `join` runs. Cables asked for over the hub need no key at all.
"""
from __future__ import annotations

import hashlib
import json
import os
import pathlib
import subprocess
import sys
import tempfile
import time

import modal

ROOT = "/srv/nodus-worker"              # the layout of the other Linux worker host
SOURCE = ROOT + "/nodus"
BUILD = SOURCE + "/build-linux"
SETUP = "/opt/nodus-setup"
VCPKG_CACHE = "/opt/nodus-vcpkg-cache"
LAWS = ROOT + "/laws"                   # built laws and their program records, when the image was given any
TARGETS = ("frontend_shell", "nodus_row_build", "nodus_row_host", "kit_test", "link_udp_test", "link_canvas_test", "link_hub_test")
ROUTER = SOURCE + "/tools/udp_router"
BUILD_CPUS = 8
GPU = "T4"
BROKER_PACKAGE = "meowdoku"             # where the broker lives, under turing/examples


def _git(repo: pathlib.Path, *args: str, at: pathlib.Path | None = None) -> bytes:
    # A checkout another account made is refused by git unless it is named safe; this names it for this one call.
    return subprocess.check_output(["git", "-c", f"safe.directory={repo.as_posix()}", "-C", str(at or repo), *args])


def _build() -> None:
    """The configure and build lines of a Linux worker host, run once while the image is made."""
    triplet = pathlib.Path("/etc/nodus/triplet").read_text().strip()
    # Modal adds a Python of its own to the image; Nodus is built against the system's, which has the headers.
    subprocess.run(["cmake", "-S", SOURCE, "-B", BUILD, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                    "-DCMAKE_TOOLCHAIN_FILE=/opt/vcpkg/scripts/buildsystems/vcpkg.cmake", f"-DVCPKG_TARGET_TRIPLET={triplet}",
                    "-DNODUS_ENABLE_TORCH=OFF", "-DPython3_EXECUTABLE=/usr/bin/python3"], check=True)
    subprocess.run(["cmake", "--build", BUILD, "-j", str(BUILD_CPUS), "--target", *TARGETS], check=True)
    # The UDP router is a project of its own (its CMakeLists.txt); the hub test meets at a broker behind it.
    subprocess.run(["cmake", "-S", ROUTER, "-B", f"{ROOT}/router", "-DCMAKE_BUILD_TYPE=Release"], check=True)
    subprocess.run(["cmake", "--build", f"{ROOT}/router"], check=True)


def _image() -> modal.Image:
    base = modal.Image.from_registry("ubuntu:24.04", add_python="3.12")
    if not modal.is_local():
        return base                      # inside the container: it runs in the image, it does not make one
    repo = pathlib.Path(__file__).resolve().parents[2]
    commit = _git(repo, "rev-parse", "HEAD").decode().strip()
    held = pathlib.Path(tempfile.gettempdir()) / "nodus-modal"
    held.mkdir(parents=True, exist_ok=True)

    def committed(path: str) -> str:     # one file as git stores it: a Windows working file may have other line ends
        data = _git(repo, "show", f"{commit}:{path}")
        out = held / f"{hashlib.sha256(data).hexdigest()[:16]}-{pathlib.PurePosixPath(path).name}"
        if not out.exists():
            out.write_bytes(data)
        return str(out)

    source = held / f"nodus-{commit}.git.tar"
    if not source.exists():
        import shutil
        import stat
        import tarfile
        one = held / f"nodus-{commit}.{os.getpid()}.git"
        subprocess.check_call(["git", "init", "-q", "--bare", str(one)])
        _git(repo, "fetch", "-q", "--depth", "1", repo.as_uri(), "HEAD", at=one)
        if _git(repo, "rev-parse", "FETCH_HEAD", at=one).decode().strip() != commit:
            raise SystemExit("the checkout's HEAD moved while it was read")
        _git(repo, "update-ref", "--no-deref", "HEAD", commit, at=one)
        partial = source.with_suffix(f".{os.getpid()}.partial")
        with tarfile.open(partial, "w") as tar:
            tar.add(one, arcname="nodus.git")
        os.replace(partial, source)

        def writable(remove, path, _):   # git's object files are read-only, which Windows will not delete
            os.chmod(path, stat.S_IWRITE)
            remove(path)
        shutil.rmtree(one, onerror=writable)
    # Each step is a layer Modal keeps: a new commit repeats only the last two, and finds the vcpkg packages (SDL3,
    # FreeType, HarfBuzz, libpng) already built in the binary cache the third one filled.
    image = (
        base.env({"VCPKG_DEFAULT_BINARY_CACHE": VCPKG_CACHE})
        .add_local_file(committed("tools/build_service/provision_linux.sh"), f"{SETUP}/provision_linux.sh", copy=True)
        .run_commands(f"bash {SETUP}/provision_linux.sh && mkdir -p {VCPKG_CACHE}")
        .add_local_file(committed("vcpkg.json"), f"{SETUP}/manifest/vcpkg.json", copy=True)
        .run_commands(f"/opt/vcpkg/vcpkg install --x-manifest-root={SETUP}/manifest --x-install-root=/tmp/nodus-vcpkg-warm"
                      f" --triplet \"$(cat /etc/nodus/triplet)\" && rm -rf /tmp/nodus-vcpkg-warm /opt/vcpkg/buildtrees")
        .apt_install("vulkan-tools", "mesa-utils")        # vulkaninfo and eglinfo, for the gpu report only
        .pip_install("cryptography")                      # the broker's one package, for the hub test
        .add_local_file(str(source), f"{SETUP}/nodus.git.tar", copy=True)
        .run_commands(f"tar -xf {SETUP}/nodus.git.tar -C {SETUP} && mkdir -p {ROOT}"
                      f" && git clone -q file://{SETUP}/nodus.git {SOURCE} && echo {commit} > {ROOT}/COMMIT")
        .run_function(_build, cpu=BUILD_CPUS, memory=16384, timeout=3600)
    )
    # Built laws are build output, not source, so they are not in the commit: a folder of <law>.so and <law>.program.json
    # (turing examples/nodus_laws/build.py --target linux-amd64) named in NODUS_MODAL_LAWS becomes the image's last layer.
    laws = os.environ.get("NODUS_MODAL_LAWS", "")
    return image.add_local_dir(laws, LAWS, copy=True) if laws else image


app = modal.App("nodus-worker", image=_image())


def _said(command: list[str], seconds: int, cwd: str | None = None) -> dict:
    """One program run to its end: its exit code, how long it took and the end of what it wrote."""
    import collections
    import threading
    began = time.monotonic()
    kept: collections.deque = collections.deque(maxlen=200)
    try:
        run = subprocess.Popen(command, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    except FileNotFoundError:
        return {"command": " ".join(command), "exit": None, "seconds": 0.0, "output": "not installed"}
    late = threading.Timer(seconds, run.kill)
    late.start()
    for line in run.stdout:              # shown as it comes (modal run prints it), and its end is kept for the result
        kept.append(line)
        print(line, end="", flush=True)
    code = run.wait()
    late.cancel()
    took = time.monotonic() - began
    text = "".join(kept) + (f"\n(stopped after {seconds} s)" if took >= seconds else "")
    return {"command": " ".join(command), "exit": code, "seconds": round(took, 1), "output": text[-6000:]}


def _machine() -> dict:
    import platform
    return {"commit": pathlib.Path(ROOT, "COMMIT").read_text().strip(), "machine": platform.machine(),
            "system": platform.platform(), "processors": os.cpu_count(),
            "compiler": subprocess.run(["g++", "--version"], stdout=subprocess.PIPE, text=True).stdout.splitlines()[0]}


@app.function(cpu=4, memory=8192, timeout=2700)
def run_test(name: str, kit_seconds: int, broker: dict[str, bytes]) -> dict:
    """One test, in a container of its own. `broker`: the UDP broker's own Python files, or none; for the hub test it runs
    here, behind the router, with a key made here."""
    work = pathlib.Path(ROOT, "test")
    work.mkdir(parents=True, exist_ok=True)
    out = _machine()
    if name != "link_hub_test":
        rest = {"link_udp_test": [], "link_canvas_test": [str(work)], "kit_test": [str(work), f"{BUILD}/nodus_row_build"]}[name]
        return {**out, name: _said([f"{BUILD}/{name}", *rest], min(kit_seconds, 1100) if name == "kit_test" else 600)}
    hub, serving = [f"{BUILD}/link_hub_test", str(work)], []
    if broker:
        for name, data in broker.items():
            at = pathlib.Path(ROOT, "broker", BROKER_PACKAGE, name)
            at.parent.mkdir(parents=True, exist_ok=True)
            at.write_bytes(data)
        sys.path.insert(0, f"{ROOT}/broker")
        from meowdoku import link_tickets
        state = pathlib.Path(ROOT, "broker-state")
        key = link_tickets.create_key(state / "secrets")
        serving.append(subprocess.Popen([f"{ROOT}/router/udp_router", "127.0.0.1", "47699"]))
        time.sleep(1.0)
        serving.append(subprocess.Popen([sys.executable, f"{ROOT}/broker/{BROKER_PACKAGE}/link_broker.py", "--state-dir", str(state),
                                         "--port", "47702"]))
        time.sleep(2.0)
        out["broker_running"] = all(one.poll() is None for one in serving)
        hub += ["127.0.0.1", "47702", str(key)]
    out["link_hub_test"] = _said(hub, 500)
    for one in serving:
        one.terminate()
    return out


def _gpu_report() -> dict:
    found = []
    for folder in ("/usr/share/vulkan/icd.d", "/etc/vulkan/icd.d", "/usr/share/glvnd/egl_vendor.d", "/etc/glvnd/egl_vendor.d"):
        if os.path.isdir(folder):
            found += [f"{folder}/{name}" for name in sorted(os.listdir(folder))]
    return {"nvidia_smi": _said(["nvidia-smi"], 60), "vulkan": _said(["vulkaninfo", "--summary"], 60),
            "egl": _said(["eglinfo", "-B"], 60), "driver_files": found}


class _Console:
    """The worker's own console on the loopback (tools/native_console.h, protocol 2): what opens a link with a rendezvous."""

    def __init__(self, port: int, token: str) -> None:
        import socket
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=20.0)
        self.read = self.sock.makefile("rb")
        self.sock.sendall(f"HELLO nodus-console/2 {token}\n".encode())
        answer = self.read.readline().decode().strip()
        if not answer.startswith("OK"):
            raise RuntimeError(f"the console refused: {answer}")

    def action(self, **request) -> dict:
        self.sock.sendall(b"SNAPSHOT\n")
        head = self.read.readline().decode().split()            # CANVAS <revision> <n>
        if len(head) != 3 or head[0] != "CANVAS":
            raise RuntimeError(f"the console answered {' '.join(head)!r} to SNAPSHOT")
        self.read.read(int(head[2]) + 1)                         # the canvas and its newline
        self.read.readline()                                     # STATE <json>
        body = json.dumps(dict(request, expected_revision=int(head[1]))).encode()
        self.sock.sendall(f"ACTION {len(body)}\n".encode() + body)
        head = self.read.readline().decode().split()            # JSON ACTION <n>, or REFUSED <why>
        if head and head[0] == "REFUSED":
            return {"handled": False, "refused": " ".join(head[1:])}
        if len(head) != 3 or head[0] != "JSON":
            raise RuntimeError(f"the console answered {' '.join(head)!r} to {request.get('op')}")
        return json.loads(self.read.read(int(head[2])))


def _peers_seen(report: pathlib.Path) -> list:
    """The other instances in this host's own graph report (nodus_graph_report.h writes them as "peers":[...])."""
    try:
        text = report.read_text(errors="replace")
        at = text.find('"peers":[')
        peers = json.JSONDecoder().raw_decode(text[at + 8:])[0] if at >= 0 else []
    except (OSError, ValueError):
        return []

    def count(tables) -> int:
        return tables if isinstance(tables, int) else len(tables or [])
    return [{"name": p.get("name"), "ticks": p.get("ticks"), "canvases": len(p.get("canvases", [])),
             "tables": sum(count(c.get("tables")) for c in p.get("canvases", []))} for p in peers]


def _work(meeting: dict, rows_cable: str, seconds: int, jobs_cable: str = "", view: str = "", more=None) -> dict:
    """A worker for `seconds`. `meeting`: the broker and one rendezvous at it. When its hub link closes it asks on the queue
    `more` for the next rendezvous and renews the link with it: same canvas, same tables, and the hub's cables follow."""
    import collections
    import secrets
    import threading

    run = pathlib.Path(ROOT, "run")
    run.mkdir(parents=True, exist_ok=True)
    token = secrets.token_urlsafe(24)
    (run / "console.token").write_text(token)
    began = time.monotonic()
    report = run / "graph.html"
    env = dict(os.environ)
    if view:   # a host keeps the graph a peer shows it only while it writes a graph report of its own (take_peer_graph)
        env["HOUSE_RUN_GRAPH"] = str(report)
    host = subprocess.Popen([f"{BUILD}/frontend_shell", "--canvas", str(run / "worker.canvas"), "--new-canvas", "--offscreen",
                             "--rate", "200", "--console-port", "0", "--console-token-file", str(run / "console.token")],
                            cwd=run, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    said: collections.deque = collections.deque(maxlen=80)
    threading.Thread(target=lambda: said.extend(host.stderr), daemon=True).start()
    out = {**_machine(), "steps": [], "readings": []}

    def stop() -> dict:
        host.terminate()
        try:
            host.wait(timeout=20)
        except subprocess.TimeoutExpired:
            host.kill()
        out["host_exit"] = host.returncode
        out["host_said"] = "".join(said)[-4000:]
        return out

    first = host.stdout.readline()
    if not first:
        out["error"] = "the host did not start"
        return stop()
    ready = json.loads(first)
    out["ready_s"] = round(time.monotonic() - began, 2)
    threading.Thread(target=lambda: [None for _ in host.stdout], daemon=True).start()
    try:
        console = _Console(ready["console_port"], token)
        steps = [dict(op="link_udp", id="home", broker_host=meeting["broker_host"], broker_port=meeting["broker_port"],
                      prefix=meeting["prefix"], role=meeting["role"], link_id=meeting["link_id"], key=meeting["key"],
                      expires_at=meeting["expires_at"]),
                 dict(op="graph_share", id="home")]       # the other instance may look at this graph
        if view:         # and this one looks at the other's, shown in its own report under this name
            steps.append(dict(op="graph_view", id="home", name=view, period_ms=2000))
        cables = ["home"]
        if rows_cable:   # rows sent as source are compiled and run here (worker_host.sh: --hub-cable, --offer-rows)
            steps += [dict(op="hub_cable", id="home", cable="rows", offered=rows_cable),
                      dict(op="rows_offer", id="rows", folder=str(run / "rows"), builder=f"{BUILD}/nodus_row_build")]
            cables.append("rows")
        if jobs_cable:   # compiled laws run here for the other instance (worker_host.sh: --hub-cable, --offer-worker)
            programs = []
            for record in sorted(pathlib.Path(LAWS).glob("*.program.json")):
                listed = json.loads(record.read_text())
                for program in listed if isinstance(listed, list) else [listed]:
                    programs.append(dict(program, library=str(pathlib.Path(LAWS, program["library"]))))
            if not programs:
                raise RuntimeError(f"no law is in this image ({LAWS}); it is made with NODUS_MODAL_LAWS naming their folder")
            steps += [dict(op="hub_cable", id="home", cable="jobs", offered=jobs_cable),
                      dict(op="worker_offer", id="jobs", programs=programs)]
            cables.append("jobs")
        while view and not report.exists() and host.poll() is None and time.monotonic() - began < 60:
            time.sleep(0.5)                      # its first report written: the host's first steps are slow until then
        out["refused"] = []
        for step in steps:
            answer = console.action(**step)
            shown = {k: v for k, v in step.items() if k not in ("key", "link_id")}
            # A console that could not place the action in time says its outcome is uncertain. It is asked once more; what
            # that answers is kept beside the first answer, and the links' own states below say what became of it.
            if "uncertain" in answer.get("refused", ""):
                time.sleep(3.0)
                answer = dict(console.action(**step), first_answer=answer["refused"])
            elif not answer.get("handled"):
                out["refused"].append({"op": step["op"], "refused": answer.get("refused", json.dumps(answer))})
            out["steps"].append({"asked": shown, "answer": {k: v for k, v in answer.items() if k != "link"}})
            if out["refused"]:
                break
        ever = {cable: False for cable in cables}
        kept = ("state", "reason", "control_sent", "control_received", "bulk_tensors_sent", "bulk_tensors_received",
                "bulk_bytes_sent", "bulk_bytes_received")
        while not out["refused"] and time.monotonic() - began < seconds and host.poll() is None:
            reading = {"at_s": round(time.monotonic() - began, 1)}
            for link in cables:
                told = console.action(op="link_report", id=link).get("link") or {}
                reading[link] = {k: told.get(k) for k in kept if told.get(k) is not None}
                ever[link] = ever[link] or reading[link].get("state") == "linked"
            state = reading["home"].get("state")
            if state == "linked" and "linked_s" not in out:
                out["linked_s"] = reading["at_s"]
            if view:
                seen = _peers_seen(report)
                if seen:                         # the last time the other instance was in this host's report
                    out["sees"] = seen
                    out["sees_at_s"] = reading["at_s"]
            last = out["readings"][-1] if out["readings"] else {}
            if any(reading[link] != last.get(link) for link in cables):
                out["readings"].append(reading)
                out["readings"] = out["readings"][:4] + out["readings"][4:][-40:]
            if state in ("closed", "failed"):    # over, until it is given its next rendezvous
                if more is None:
                    break
                more.put(meeting["prefix"], partition="asked")
                given = more.get(timeout=60, partition="given")
                if not given:
                    out["error"] = "no rendezvous came to renew the link with"
                    break
                answer = console.action(op="link_renew", id="home", link_id=given["link_id"], key=given["key"], expires_at=given["expires_at"])
                out.setdefault("renewals", []).append({"at_s": round(time.monotonic() - began, 1), "after": reading["home"].get("reason", state),
                                                       "answer": answer.get("refused") or bool(answer.get("handled"))})
            elif state == "linked" and out.get("renewals") and "linked_again_s" not in out["renewals"][-1]:
                out["renewals"][-1]["linked_again_s"] = reading["at_s"]
            time.sleep(2.0)
        out["cables"] = ever
        out["linked"] = ever["home"]
    except Exception as error:                   # the report still says what the host wrote
        out["error"] = f"{type(error).__name__}: {error}"
    return stop()


@app.function(cpu=2, memory=4096, timeout=3600, max_containers=1)
def worker(meeting: dict, rows_cable: str, seconds: int, jobs_cable: str = "", view: str = "", more=None) -> dict:
    return _work(meeting, rows_cable, min(seconds, 3300), jobs_cable, view, more)


@app.function(cpu=2, memory=4096, timeout=3600, max_containers=1, gpu=GPU)
def worker_gpu(meeting: dict, rows_cable: str, seconds: int, jobs_cable: str = "", view: str = "", more=None) -> dict:
    return {"gpu": _gpu_report(), **_work(meeting, rows_cable, min(seconds, 3300), jobs_cable, view, more)}


@app.function(cpu=2, memory=4096, timeout=900)
def build_row(source: str) -> dict:
    """One row of the checkout built by the row builder, as a row worker would build it: what it prints, whole."""
    return {**_machine(), "row_build": _said([f"{BUILD}/nodus_row_build", f"{SOURCE}/{source}"], 600)}


@app.function(cpu=1, memory=2048, timeout=300, gpu=GPU)
def gpu_report() -> dict:
    return {**_machine(), **_gpu_report()}


def _show(result: dict) -> None:
    for key, value in result.items():
        if isinstance(value, dict) and "output" in value:
            print(f"--- {key}: {value['command']} (exit {value['exit']}, {value['seconds']} s)\n{value['output'].rstrip()}")
        else:
            print(f"{key}: {json.dumps(value) if isinstance(value, (dict, list)) else value}")


def _examples(turing_root: str) -> pathlib.Path:
    return pathlib.Path(turing_root or pathlib.Path(__file__).resolve().parents[3] / "turing") / "examples"


@app.local_entrypoint()
def tests(kit_seconds: int = 1100, turing_root: str = "") -> None:
    package = _examples(turing_root) / BROKER_PACKAGE
    names = ("link_broker.py", "link_tickets.py", "relay.py")
    broker = {name: (package / name).read_bytes() for name in names} if (package / names[0]).exists() else {}
    if not broker:
        print(f"no broker at {package}: link_hub_test runs without its UDP part")
    wanted = ["link_udp_test", "link_canvas_test", "link_hub_test"] + (["kit_test"] if kit_seconds else [])
    result = {}                                      # side by side: none needs another
    for one in run_test.starmap([(name, kit_seconds, broker) for name in wanted]):
        result.update(one)
    _show(result)
    wrong = [name for name, value in result.items() if isinstance(value, dict) and value.get("exit") != 0]
    if wrong or result.get("broker_running") is False:
        raise SystemExit("failed: " + ", ".join(wrong or ["the broker did not stay up"]))


@app.local_entrypoint()
def gpu() -> None:
    _show(gpu_report.remote())


@app.local_entrypoint()
def row(source: str) -> None:
    result = build_row.remote(source)
    _show(result)
    if result["row_build"]["exit"] != 0:
        raise SystemExit(1)


@app.local_entrypoint()
def join(broker: str, prefix: str, key_file: str, rows_cable: str = "", seconds: int = 120, gpu: bool = False,
         turing_root: str = "", jobs_cable: str = "", view: str = "") -> None:
    host, _, port = broker.rpartition(":")
    key = pathlib.Path(key_file).read_bytes()
    if len(key) != 32 or not host or not port.isdigit():
        raise SystemExit("--broker is HOST:PORT and --key-file holds the broker's 32 bytes")
    sys.path.insert(0, str(_examples(turing_root)))
    from meowdoku import link_broker                 # the broker's own issuer; the key stays in this process
    meeting = link_broker.rendezvous(key, prefix, "engine")     # the dialer's side: the other instance is udp-host
    meeting.update(broker_host=host, broker_port=int(port))
    function = worker_gpu if gpu else worker
    with modal.Queue.ephemeral() as more:            # a closed link's next rendezvous is issued here, for as long as this runs
        call = function.spawn(meeting, rows_cable, seconds, jobs_cable, view, more)
        while True:
            try:
                result = call.get(timeout=2)
                break
            except (TimeoutError, modal.exception.TimeoutError):
                pass
            if more.get(block=False, partition="asked"):
                more.put(link_broker.rendezvous(key, prefix, "engine"), partition="given")
                print("the link closed; its next rendezvous was issued", flush=True)
    host_said = result.pop("host_said", "")
    _show(result)
    print("--- what the worker wrote\n" + host_said.rstrip())
    wrong = [result["error"]] if result.get("error") else []
    wrong += [f"{step['op']} was refused: {step['refused']}" for step in result.get("refused", [])]
    wrong += [f"link {name} never linked" for name, linked in result.get("cables", {"home": False}).items() if not linked]
    if view and not any(peer.get("name") == view and peer.get("tables") for peer in result.get("sees", [])):
        wrong.append(f"this worker's report never held the graph of {view}")
    if wrong:
        raise SystemExit("not joined: " + "; ".join(wrong))

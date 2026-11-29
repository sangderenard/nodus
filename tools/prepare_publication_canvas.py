"""Prepare an unstarted Nodus publication canvas for one endpoint of a private link."""
import argparse
from pathlib import Path
import re
import sys
import struct


def folder_state(folder, reading):
    encoded = str(folder).encode("utf-8")
    magic = b"NFR1" if reading else b"NFW1"
    data = struct.pack("<4sII", magic, 1, len(encoded)) + encoded
    if reading:
        data += struct.pack("<Q", 256 << 20)
    return data.hex()


def prepare(source, arrivals, link, host_key=None, port=None, prefix=None):
    if not re.fullmatch(r"[A-Za-z0-9_.-]{1,60}", link):
        raise ValueError("invalid native link row ID")
    if not source.is_absolute() or not arrivals.is_absolute() or source.resolve() == arrivals.resolve():
        raise ValueError("source and arrivals must be distinct absolute directories on the target host")
    if not source.is_dir() or not arrivals.is_dir():
        raise ValueError("both file row directories must exist")
    template = Path(__file__).with_name("publication_files.canvas.in").read_text(encoding="utf-8")
    canvas = template.replace("@LINK@", link).replace("@SOURCE@", folder_state(source, True))
    canvas = canvas.replace("@ARRIVALS@", folder_state(arrivals, False))
    if any(value is not None for value in (host_key, port, prefix)):
        if not host_key or not host_key.is_absolute() or not host_key.is_file() or any(c in str(host_key) for c in "\r\n"):
            raise ValueError("the existing host key must have an absolute single-line path")
        if not prefix or not re.fullmatch(r"[A-Za-z0-9_.-]{1,60}", prefix) or port is None or not 0 <= port <= 65535:
            raise ValueError("give an explicit native link prefix and loopback listener port")
        if host_key.stat().st_size != 32:
            raise ValueError("the native listener key must contain exactly 32 bytes")
        canvas += f"LINK_HOST {link} {prefix} {port} 0 {host_key}\n"
    return canvas


def tool_package(files, mesh):
    # std::quoted uses backslash escapes. Forward-slash absolute paths are valid on Windows too.
    def quoted(value):
        if "\n" in value or "\r" in value:
            raise ValueError("row paths must fit a single package record")
        return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'

    prefix, suffix = ("", ".dll") if sys.platform == "win32" else ("lib", ".dylib" if sys.platform == "darwin" else ".so")
    lines = ['NODUSPKG V1', 'OWNER "publication-file-rows"', 'VERSION "1"', 'ROOT "."']
    for stem in ("file_read", "file_write", "tensor_returns", "tensor_mint", "mesh_seal", "mesh_sign"):
        directory = mesh if stem.startswith("mesh_") else files
        path = (directory / (prefix + stem + suffix)).resolve(strict=True)
        if not path.is_file():
            raise ValueError(f"row library is not a file: {path}")
        lines.append(f'TOOL {stem} "{stem}" {quoted(path.as_posix())} 0 2 ""')
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest="mode", required=True)
    canvas = modes.add_parser("canvas", help="render a native V4 canvas without starting an endpoint")
    canvas.add_argument("--source", required=True, type=Path)
    canvas.add_argument("--arrivals", required=True, type=Path)
    canvas.add_argument("--link", required=True)
    canvas.add_argument("--host-key", type=Path)
    canvas.add_argument("--port", type=int)
    canvas.add_argument("--prefix")
    package = modes.add_parser("package", help="reference the six measured platform row libraries")
    package.add_argument("--file-rows", required=True, type=Path)
    package.add_argument("--mesh-rows", required=True, type=Path)
    for mode in (canvas, package):
        mode.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    if args.mode == "canvas":
        content = prepare(args.source, args.arrivals, args.link, args.host_key, args.port, args.prefix)
    else:
        content = tool_package(args.file_rows, args.mesh_rows)
    with args.output.open("x", encoding="utf-8", newline="\n") as destination:
        destination.write(content)


if __name__ == "__main__":
    main()

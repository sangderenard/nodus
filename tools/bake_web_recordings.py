"""Prepare compressed browser delivery files from completed VCR archives."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import shutil
import subprocess


def bake_take(take: Path, ffmpeg: str):
    target = take / "playback.mp4"
    if target.is_file() and target.stat().st_size:
        return False
    manifest = json.loads((take / "decision.json").read_text())
    if not manifest.get("recording") or not manifest.get("frames"):
        return False
    source = take / "frames.mkv"
    if source.is_file() and source.stat().st_size:
        inputs = ["-i", str(source)]
    else:
        source = take / "frames.rgba"
        expected = manifest["width"] * manifest["height"] * manifest["frames"] * 4
        if not source.is_file() or source.stat().st_size != expected:
            return False
        inputs = ["-f", "rawvideo", "-pixel_format", "rgba", "-video_size",
                  f'{manifest["width"]}x{manifest["height"]}', "-framerate", "25", "-i", str(source)]
    temporary = take / "playback.mp4.part"
    try:
        subprocess.run([ffmpeg, "-hide_banner", "-loglevel", "error", "-nostdin", "-y", *inputs,
                        "-an", "-c:v", "libx264", "-preset", "medium", "-crf", "16",
                        "-pix_fmt", "yuv420p", "-movflags", "+faststart", "-f", "mp4", str(temporary)], check=True)
        if not temporary.stat().st_size:
            raise ValueError("Empty delivery video")
        temporary.replace(target)
    except BaseException:
        temporary.unlink(missing_ok=True)
        raise
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("recordings", type=Path)
    parser.add_argument("--ffmpeg", default=shutil.which("ffmpeg"))
    args = parser.parse_args()
    if not args.ffmpeg:
        parser.error("FFmpeg is required")
    for receipt in sorted(args.recordings.glob("take-*/decision.json")):
        try:
            if bake_take(receipt.parent, args.ffmpeg):
                print(receipt.parent.name, (receipt.parent / "playback.mp4").stat().st_size, flush=True)
        except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as error:
            print(f"{receipt.parent.name}: {error}", flush=True)


if __name__ == "__main__":
    main()

"""Trace reconstruction from existing Nodus order and tensor identities."""
import importlib.util
from pathlib import Path

_source = Path(__file__).resolve().parents[1] / "tools/house_load/video_profile.py"
_spec = importlib.util.spec_from_file_location("video_profile", _source)
profile = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(profile)


def test_copy_then_handle_reuse():
    events = [
        (1000, "board_order", 9, 8), (1001, "library_order", 9, 7),
        (1002, "ticket", 9, 8), (1003, "draw", 9, 0),
        (1004, "pixels", 9, 45), (1005, "mixer_in", 45, 0),
        (1006, "mixer_out", 45, 47), (1007, "display", 47, 0),
        (1008, "ticket", 10, 8), (1009, "draw", 10, 0),
        (1010, "pixels", 10, 47), (1011, "mixer_in", 47, 0),
        (1012, "mixer_out", 47, 45), (1013, "display", 45, 0),
    ]
    first, second = profile.paths(events)
    assert "library_order" not in first
    assert first["display"] == 1007 and second["display"] == 1013
    assert first["mixer_in"] == 1005 and second["mixer_in"] == 1011


def test_incomplete_and_out_of_order_intervals_are_not_times():
    assert profile.spans(900, None, 1000) is None
    assert profile.spans(900, 800, 1100) is None
    assert profile.spans(1000, 1250, 2000) == [.25, .75, 1.]


def test_sweep_skips_transition_and_other_feed(tmp_path, capsys):
    path = tmp_path / "video.log"
    with path.open("w") as log:
        for i, value in [(7, 100), (8, 4), (9, 6)]:
            print(f"[shader profile] off=direct index={i} lights=0 samples=4 optics=1 "
                  "gpu_ms=1,2,3,4,5,6 cpu_ms=1,2,3,4,5,6 wait_ms=3", file=log)
            print("[video profile] feed=1 draw_ms=99 output_ms=1 gap_ms=2 sent=1", file=log)
            print(f"[video profile] feed=0 draw_ms={value} output_ms=1 gap_ms=2 sent=1", file=log)
    samples, events = profile.read_log(path)
    profile.shader_report(samples)
    lines = capsys.readouterr().out.splitlines()
    assert next(line for line in lines if line.startswith("direct")).split()[:3] == ["direct", "2", "5.000"]
    assert not events

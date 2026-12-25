"""Summarize the existing house loader log. No graph calls or wall-clock guesses.

Usage: python video_profile.py path/to/video-*.log
Times are milliseconds. GPU queue intervals include any starvation between
timestamps. CPU submission and GPU execution overlap; do not add their totals.
"""
from collections import Counter, defaultdict
from pathlib import Path
from statistics import median, mean
import math
import re
import sys

PATH = re.compile(r'\[video path\] (\d+) (\w+) (\d+) (\d+)')
PROFILE = re.compile(r'\[shader profile\] off=(\S+) index=(\d+) lights=(\d+) samples=(\d+) optics=(\d+) '
                     r'gpu_ms=([\d.,]+) cpu_ms=([\d.,]+) wait_ms=([\d.]+)')
DRAWS = re.compile(r'\[video profile\] feed=0 draw_ms=([\d.]+) output_ms=([\d.]+) gap_ms=([\d.]+)')
PASSES = ('setup', 'shadow', 'sky/clear', 'materials', 'resolve', 'lens')
FRAME_EVENTS = {'mixer_in', 'copy', 'mixer_out', 'antenna_in', 'antenna_out', 'display'}
JOB_EVENTS = {'board_order', 'library_order', 'dispatch', 'worker', 'ticket', 'receipt', 'library_ack', 'board_ack'}


def read_log(path):
    events, rows = [], []
    pending = None
    with Path(path).open(encoding='utf-8', errors='replace') as log:
        for line in log:
            if match := PATH.search(line):
                us, event, key, value = match.groups()
                events.append((int(us), event, int(key), int(value)))
            elif match := PROFILE.search(line):
                phase, index, lights, samples, optics, gpu, cpu, wait = match.groups()
                pending = (phase, int(index), list(map(float, gpu.split(','))),
                           list(map(float, cpu.split(','))), float(wait), (lights, samples, optics))
            elif pending and (match := DRAWS.search(line)):
                rows.append((*pending, *map(float, match.groups())))
                pending = None
    return rows, sorted(events, key=lambda e: e[0])


def shader_report(rows):
    groups = defaultdict(list)
    for i, row in enumerate(rows):
        phase, index = row[:2]
        # Drop the first eight draws after a change, including initial warm-up.
        if (i if phase == 'fixed' else index) >= 8:
            groups[phase].append(row)
    if not groups:
        print('No warmed-up player shader samples.')
        return
    print('Player draw medians in ms after 8 warm-up draws per block')
    print(f'{"Disabled":32} {"n":>5} {"draw":>8} {"gap":>8} {"finish":>8}', *(f'{p:>9}' for p in PASSES))
    for name, samples in groups.items():
        values = [median(r[i] for r in samples) for i in (6, 8, 4)]
        gpu = [median(v) for v in zip(*(r[2] for r in samples))]
        print(f'{name:32} {len(samples):5}', *(f'{v:8.3f}' for v in values), *(f'{v:9.3f}' for v in gpu))
    ref = groups.get('full') or groups.get('fixed')
    if ref:
        print('Reference CPU submission medians in the same pass order',
              *(f'{median(v):.3f}' for v in zip(*(r[3] for r in ref))))
        print('Reference light count, requested MSAA samples, lens on', *ref[-1][5])
    if 'fixed' not in groups and len(groups) < 14:
        print('Incomplete sweep. Allow more check time for 864 draws.')


def paths(events):
    # Generations are per card. Only the player raster emits a draw event.
    # Follow the mixer's copy to its new tensor handle. A reused handle starts
    # another lifetime. Never infer a missing timestamp from a nearby frame.
    jobs = defaultdict(dict)
    raster = {}
    handles = {}
    for us, event, key, value in events:
        if event in JOB_EVENTS:
            job = jobs[value, key]
            if event == 'ticket':
                raster[key] = job
        elif event in FRAME_EVENTS:
            job = handles.get(key)
            if job is None:
                continue
            if event == 'mixer_out':
                handles[value] = job
            if event == 'display':
                del handles[key]
        else:
            job = raster.get(key)
            if job is None:
                continue
            if event == 'pixels':
                handles[value] = job
        job[event] = us
    return sorted((j for j in jobs.values() if 'draw' in j), key=lambda j: j['draw'])


def summarize(title, names, records):
    print(title, f'({len(records)} complete samples)')
    if not records:
        return
    for name, values in zip(names, zip(*records)):
        ordered = sorted(values)
        p95 = ordered[math.ceil(.95 * len(ordered)) - 1]
        print(f'  {name:28} median {median(values):7.3f}   mean {mean(values):7.3f}   p95 {p95:7.3f}')


def spans(*times):
    if None in times or any(a > b for a, b in zip(times, times[1:])):
        return None
    return [(b-a)/1000 for a, b in zip(times, times[1:])] + [(times[-1]-times[0])/1000]


def path_report(frames):
    gap, video, output = [], [], []
    for old, new in zip(frames[8:], frames[9:]):
        # Previous output to next draw. The display branch runs in parallel.
        times = [old.get(k) for k in ('pixels', 'receipt', 'library_ack', 'board_ack')]
        times += [new.get(k) for k in ('board_order', 'library_order', 'dispatch', 'worker', 'ticket', 'draw')]
        if record := spans(*times):
            gap.append(record)
        if record := spans(*(old.get(k) for k in ('rendered', 'readback', 'pixels'))):
            output.append(record)
        if record := spans(*(old.get(k) for k in ('pixels', 'mixer_in', 'copy', 'mixer_out',
                                                  'antenna_in', 'antenna_out', 'display'))):
            video.append(record)
    summarize(f'Inter-draw gap in ms from {max(0,len(frames)-9)} intervals',
              ('raster return', 'worker to library', 'library to Phong board', 'board to next order',
               'order to library', 'library dispatch', 'dispatch to raster row', 'raster input drain',
               'ticket to draw', 'total gap'), gap)
    summarize('Frame output in ms', ('read pixels', 'tensor and publish', 'total output'), output)
    summarize('Parallel delivery to shell in ms',
              ('pixels to mixer', 'held before copy', 'mixer copy and publish', 'mixer to antenna',
               'antenna to output', 'output to shell', 'total delivery'), video)


if __name__ == '__main__':
    rows, events = read_log(sys.argv[1])
    shader_report(rows)
    if events:
        counts = Counter(event for _, event, _, _ in events)
        print("Frame events", *(f"{name}={counts[name]}" for name in
              ("pixels", "mixer_in", "mixer_out", "antenna_in", "antenna_out", "display")))
        path_report(paths(events))

"""Render a tuner visit's retained offers and their measurements as Markdown."""
import argparse
from contextlib import redirect_stdout
from collections import Counter, defaultdict
import json
import math
from pathlib import Path
import statistics
import sys


def events(path):
    with path.open(encoding="utf-8") as stream:
        for number, line in enumerate(stream, 1):
            try:
                yield json.loads(line)
            except ValueError as error:
                if stream.read(1) or line.endswith("\n"):
                    raise ValueError(f"{path}:{number}: {error}") from error
                print("Ignored a partially written final journal entry.", file=sys.stderr)


def key(event):
    return event.get("round"), event.get("offer")


def number(value):
    return isinstance(value, (int, float)) and math.isfinite(value)


def metric(windows, name):
    values = [w[name] for w in windows if number(w.get(name))]
    if not values:
        return "unmeasured"
    return f"{statistics.median(values):.3g} ({min(values):.3g}–{max(values):.3g}, n={len(values)})"


def suppression_reads(record, contract):
    allowed = contract["suppression"]

    def listed(name):
        return name not in (contract["control"], contract["video"]) and any(
            name == root or name.startswith(root + "/") for root in allowed
        )

    paths = {}
    counts = defaultdict(lambda: defaultdict(Counter))
    for entry in events(record):
        if entry["kind"] == "graph":
            names = [table[2] for table in entry["tables"]]
            paths = {
                index: (names[a], names[b])
                for index, (a, b, _, _, keep) in enumerate(entry["paths"])
                if keep > 0 and names[a] != contract["control"] and names[b] != contract["video"]
                and (listed(names[a]) or listed(names[b]))
            }
        elif (entry["kind"] == "window" and entry["sound"]
              and entry["phase"] in {"reference", "trial"} and entry.get("ticks", 0) > 0):
            reads = entry.get("reads", [])
            for index, path in paths.items():
                if index < len(reads):
                    reads_per_tick = reads[index] / entry["ticks"]
                    counts[path][entry["phase"]][reads_per_tick] += 1
    return counts


def show_suppression_reads(record, contract):
    print("### Delivery on allowlisted connections\n")
    counts = suppression_reads(record, contract)
    active = {path: phases for path, phases in counts.items()
              if any(value > 0 for values in phases.values() for value in values)}
    if not active:
        print("The recorded search windows have no traffic on these connections.\n")
        return
    print("Reads per 36 ticks, normalized for window length. These are windows the tuner accepted as sound.\n")
    print("| Connection | Reference range | Trial range | Trial windows below reference range |")
    print("| --- | --- | --- | --- |")
    for (source, destination), phases in sorted(active.items()):
        def span(values):
            return f"{36 * min(values):.2f}–{36 * max(values):.2f}" if values else "unmeasured"

        reference, trial = phases["reference"], phases["trial"]
        below = sum(count for value, count in trial.items() if value < min(reference)) if reference else None
        tally = f"{below} of {sum(trial.values())}" if below is not None else "unmeasured"
        print(f"| `{source}` → `{destination}` | {span(reference)} | {span(trial)} | {tally} |")
    print()


def display(log, record=None):
    decisions = []
    windows = defaultdict(list)
    tables = []
    live = []
    endings = []
    incumbents = []
    reference_changes = []
    contract = None
    for event in events(log):
        kind = event.get("kind")
        if kind == "graph":
            tables = event.get("tables", [])
        elif kind == "contract":
            contract = event
        elif kind == "offer":
            decisions.append(event)
        elif kind == "offer_window":
            windows[key(event)].append(event)
        elif kind == "best":
            incumbents.append(event)
        elif kind == "rebaseline":
            reference_changes.append(event)
        elif kind in {"turns", "kept"}:
            live.append(event)
        elif kind in {"end", "visit_end"}:
            endings.append(event)

    print("# Tuner offers\n")
    kept = any(e.get("kind") == "kept" and e.get("done") for e in live)
    if kept:
        print("The tuner kept a configuration on the graph.\n")
    elif endings or any(e.get("kind") == "kept" for e in live):
        print("The visit ended without keeping a configuration.\n")
    else:
        print("The journal has no terminal result. The visit may still be running or may have been interrupted.\n")

    for e in endings:
        reason = e.get("why") or e.get("verdict") or e.get("reason")
        if reason:
            print(f"- {reason}")

    print("\n## House contract measurements\n")
    if contract:
        print(f"Control boundary **{contract['control']}**. Video boundary **{contract['video']}**.\n")
        if contract.get("supply"):
            print("Supply tables and their cables are excluded from local tuning metrics.\n")
            for name in contract["supply"]:
                print(f"- {name}")
            print()
        if contract["suppression"]:
            print("The contract permits reduced demand from these subgraphs on latest-state connections.\n")
            for name in contract["suppression"]:
                print(f"- {name}")
            print()
        print("Scheduled tick wall time excludes pacing sleeps. A zero frame count in a quiet window gives no "
              "active-use frame-rate estimate. Control-to-video latency needs a correlated control and visible frame.\n")
        if record and contract["suppression"]:
            show_suppression_reads(record, contract)
    else:
        print("Control-to-video latency, delivered video frame rate, and total scheduled tick wall time are unmeasured "
              "in this journal. The table timing, delivery freshness, and optional camera observations below "
              "are the measurements used or recorded by this tuner.\n")

    if reference_changes:
        print("## Reference windows taken again\n")
        for event in reference_changes:
            print(f"- {event['why']}")
        print()

    if not decisions:
        print(f"The journal has {len(incumbents)} incumbent records and no offer decisions with paired evidence.\n")
        for e in incumbents:
            print(f"- After {e.get('tried', '?')} trials, the tuner selected a configuration changing "
                  f"{len(e.get('set', []))} tables on the copy.")
        return

    gains = lambda e: [g for g in e.get("paired_gains", []) if number(g)]
    promoted = [e for e in decisions if e.get("retained") and e.get("stage") == "search"]
    final_checks = [e for e in decisions if e.get("stage") == "confirmation"]
    rejected = [e for e in decisions if not e.get("retained") and e.get("stage") != "confirmation"]
    ranked = sorted((e for e in rejected if gains(e)), key=lambda e: statistics.mean(gains(e)), reverse=True)
    failures = Counter(e.get("why") or "No decision reason recorded" for e in rejected)
    latest_failures = list({e.get("why"): e for e in rejected if not gains(e)}.values())[-5:]

    def show(e):
        round_id, offer_id = key(e)
        selected = windows[key(e)]
        paired = gains(e)
        state = e.get("state", [])
        reference = e.get("reference", [])
        print(f"### Round {round_id}, offer {offer_id}\n")
        print(f"{e['why']}. The offer changes {len(state)} tables. Its comparison reference changes "
              f"{len(reference)} tables.\n")
        if paired:
            uncertainty = (f", standard error {statistics.stdev(paired) / math.sqrt(len(paired)):+.2%}"
                           if len(paired) > 1 else "")
            print(f"Mean paired gain {statistics.mean(paired):+.2%} across {len(paired)} pairs{uncertainty}.\n")
        else:
            print("There were no completed measurement pairs for this decision.\n")

        if selected:
            columns = [("Score", "score"), ("Table tick ms", "table_tick_ms"), ("Table work ms", "table_work_ms"),
                       ("Freshness", "freshness")]
            if contract:
                columns += [("Scheduled tick ms", "scheduled_tick_wall_ms"), ("Video frames/s", "video_output_fps"),
                            ("Control-to-video ms", "control_to_video_ms")]
            else:
                columns += [("Camera response ms", "camera_response_ms"), ("Route frame ms", "route_frame_ms")]
            print("| Windows | " + " | ".join(label for label, _ in columns) + " |")
            print("| " + " | ".join(["---"] * (len(columns) + 1)) + " |")
            for role, samples in sorted(group_windows(selected).items()):
                print(f"| {role.replace('_', ' ')} | " + " | ".join(metric(samples, field) for _, field in columns) + " |")
            print()
            for failure, count in Counter(w["why"] for w in selected if not w.get("sound") and w.get("why")).items():
                print(f"- {count} windows reported {failure}")
            deliveries = [w["delivery"] for w in selected if "delivery" in w]
            if deliveries:
                d = deliveries[-1]
                floor = f" The current scoring rule expected at least {d['minimum_reads']:.1f} reads." if "minimum_reads" in d else ""
                print(f"- Last delivery failure on {d['from']} → {d['to']}. "
                      f"{d['writes']} written, {d['reads']} read, {d['refused']} refused, "
                      f"{d['overwritten']} overwritten.{floor}")
            if deliveries or any(not w.get("sound") and w.get("why") for w in selected):
                print()
        if state:
            print("<details><summary>Exact table settings</summary>\n\n"
                  "Table settings are listed as mode, skip, clock, and, when present, batch and workers. "
                  "A value of −2 leaves the setting unchanged.\n\n```text")
            for index, *settings in state:
                table = tables[index] if 0 <= index < len(tables) else None
                name = f"{table[2]} (canvas {table[0]}, module {table[1]})" if table else f"table {index}"
                print(name, *settings)
            print("```\n\n</details>\n")

    for title, group in (
        ("Offers that improved the copy search", promoted),
        ("Final comparisons with the original settings", final_checks),
        ("Strongest declined offers with paired evidence", ranked[:5]),
        ("Recent failures without paired evidence", latest_failures),
    ):
        print(f"## {title}\n")
        if not group:
            print("No decisions recorded.\n")
        for e in group:
            show(e)

    if failures:
        print("## Why other offers were declined\n")
        for reason, count in failures.most_common():
            print(f"- {count} offers — {reason}")

    if live:
        print("\n## Live graph decisions\n")
        for e in live:
            if e["kind"] == "turns":
                print(f"- Round {e.get('round')}, offer {e.get('offer')}. {e['better']} of {e['pairs']} live pairs improved."
                      + (f" {e['why']}." if e["why"] else ""))
            else:
                print(f"- Round {e.get('round')}, offer {e.get('offer')}. "
                      + ("Confirmed on the live graph." if e["done"] else "The graph did not confirm the settings."))


def group_windows(windows):
    groups = defaultdict(list)
    for window in windows:
        groups[window["role"]].append(window)
    return groups


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("journal", type=Path, help="Path to evidence.jsonl")
    parser.add_argument("--record", type=Path, help="Same visit's record.jsonl for allowlisted connection counts")
    parser.add_argument("--output", type=Path, help="Write the report as UTF-8 Markdown")
    args = parser.parse_args()
    if args.output:
        with args.output.open("w", encoding="utf-8") as output, redirect_stdout(output):
            display(args.journal, args.record)
    else:
        sys.stdout.reconfigure(encoding="utf-8")
        display(args.journal, args.record)

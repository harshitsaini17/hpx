#!/usr/bin/env python3
# Copyright (c) 2027 Harshit Saini
# SPDX-License-Identifier: BSL-1.0
#
"""Turn results/raw/*.csv into the tables of README.md.

usage: analyze.py          rewrite the generated tables
       analyze.py --check  fail if the tables in README.md don't match the data
       analyze.py --compare <name>  compare results/<name> with the published results
"""
import csv
import re
import sys
from collections import defaultdict
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parent.parent
RAW = ROOT / "results" / "raw"
VERSIONS = ("mask", "relay", "direct")
NET_NAMES = {"unlimited": "unlimited", "10G": "10 Gbit/s", "1G": "1 Gbit/s"}
# all generator state is seeded, the output depends only on the raw data
BOOTSTRAP = 10000


def load(name, folder=RAW):
    numbers = {
        "cores", "threads", "pass", "localities", "kb", "permille", "round", "ms",
        "caller_received", "caller_sent", "busiest", "all_sent", "caller_peak_kb",
        "others_peak_kb", "ok",
    }
    with open(folder / f"{name}.csv") as f:
        rows = [
            {k: float(v) if k in numbers else v for k, v in r.items()}
            for r in csv.DictReader(f)
        ]
    wrong = sum(r["ok"] != 1 for r in rows)
    if wrong:
        raise SystemExit(f"{name}: {wrong} runs with a wrong result")
    return rows


def group(rows, *keys):
    groups = defaultdict(list)
    for r in rows:
        groups[tuple(r[k] for k in keys)].append(r)
    return groups


def median(rows, key="ms"):
    return float(np.median([r[key] for r in rows]))


def ratio(rows, a, b):
    """Median of time(a) / time(b) within the same round, 95% interval.

    The bootstrap resamples the passes first and the rounds inside of them, as
    rounds of one process are not independent of each other.
    """
    passes = defaultdict(dict)
    for r in rows:
        passes[r["pass"]].setdefault(r["round"], {})[r["version"]] = r["ms"]
    data = np.array([[t[a] / t[b] for t in p.values()] for p in passes.values()])
    count, rounds = data.shape  # fails if a pass has missing rounds
    rng = np.random.default_rng(1)
    chosen = rng.integers(count, size=(BOOTSTRAP, count, 1))
    inside = rng.integers(rounds, size=(BOOTSTRAP, count, rounds))
    medians = np.median(data[chosen, inside].reshape(BOOTSTRAP, -1), axis=1)
    low, high = np.percentile(medians, (2.5, 97.5))
    return float(np.median(data)), float(low), float(high)


def mb(x):
    return f"{x / 1e6:.2f}" if x < 1e6 else f"{x / 1e6:.1f}"


def ms(x):
    return f"{x:.2f}" if x < 10 else f"{x:.1f}" if x < 100 else f"{x:.0f}"


def interval(r):
    return f"{r[0]:.2f} [{r[1]:.2f}, {r[2]:.2f}]"


def table(header, rows, left=1):
    align = [":---" if i < left else "---:" for i in range(len(header))]
    lines = [header, align, *rows]
    return "\n".join("| " + " | ".join(str(c) for c in line) + " |" for line in lines)


def network_table():
    with open(RAW / "network.csv") as f:
        rows = list(csv.DictReader(f))
    out = []
    for net, delay, rate in (("unlimited", "none", "none"), ("10G", "50 µs", "10 Gbit/s"),
                             ("1G", "100 µs", "1 Gbit/s")):
        mine = [r for r in rows if r["net"] == net]
        rtt = np.median([float(r["rtt_us"]) for r in mine])
        speed = np.median([float(r["gbit_per_s"]) for r in mine])
        out.append([NET_NAMES[net], delay, rate, f"{rtt:.0f} µs", f"{speed:.2f} Gbit/s"])
    return table(["network", "one-way delay (set)", "rate (set)",
                  "round trip (measured)", "throughput (measured)"], out)


def check_table(folder=RAW):
    text = (folder / "check.txt").read_text()
    found = re.findall(
        r"^seed \d+, (\d+) localities: (\d+) runs, (\d+) failed, (\d+) with", text, re.M)
    out = []
    for n in sorted({f[0] for f in found}):
        mine = [f for f in found if f[0] == n]
        total = [sum(int(f[i]) for f in mine) for i in (1, 2, 3)]
        out.append([n, len(mine), f"{total[0]:,}", f"{total[2]:,}", total[1]])
    bug = re.search(r"^deliberate bug: .*?: (\d+) runs, (\d+) failed", text, re.M)
    runs = sum(int(f[1]) for f in found)
    failed = sum(int(f[2]) for f in found)
    return table(["localities", "seeds", "calls", "with a throwing predicate", "failed"],
                 out, 0) + (
        f"\n\n{runs:,} calls, {failed} failed. With a deliberate bug in one version "
        f"(`BREAK=1`), {bug[2]} of {bug[1]} calls are reported as wrong.")


def size_name(kb):
    return f"{kb:.0f} kB" if kb < 1000 else f"{kb / 1000:.0f} MB"


def main_table(net, place):
    groups = group(load("main"), "net", "place", "kb", "permille")
    out = []
    for kb in (10, 1000, 64000):
        for pm in (10, 100, 500, 1000):
            rows = groups[net, place, kb, pm]
            t = [median([r for r in rows if r["version"] == v]) for v in VERSIONS]
            out.append([size_name(kb), f"{pm / 10:.0f}%", *map(ms, t),
                        interval(ratio(rows, "mask", "direct")),
                        interval(ratio(rows, "relay", "direct"))])
    return table(["input", "matches", "mask, ms", "relay, ms", "direct, ms",
                  "mask / direct", "relay / direct"], out, 0)


def traffic_table():
    groups = group(load("traffic"), "localities", "permille", "place", "version")
    out = []
    for place in ("same", "shifted"):
        for pm in (10, 500):
            for n in (2, 4, 6, 8, 12):
                row = [place, f"{pm / 10:.0f}%", n]
                for v in VERSIONS:
                    rows = groups[n, pm, place, v]
                    got = median(rows, "caller_received") + median(rows, "caller_sent")
                    row.append(mb(got))
                out.append(row)
    return table(["output", "matches", "localities", "mask, MB", "relay, MB", "direct, MB"],
                 out, 1)


def memory_table():
    groups = group(load("memory"), "place", "version")
    out = []
    for place in ("same", "shifted"):
        for v in VERSIONS:
            rows = groups[place, v]
            out.append([place, v, f"{median(rows, 'caller_peak_kb') * 1024 / 1e6:.0f}",
                        f"{median(rows, 'others_peak_kb') * 1024 / 1e6:.0f}"])
    return table(["output", "version", "caller, MB", "other localities (largest), MB"], out, 2)


CHUNK_VERSIONS = {
    "mask": "`mask`, 8 chunks", "relay": "`relay`, 8 chunks", "direct": "`direct`, no limit",
    "limited": "`direct`, 8 chunks, input order", "spread": "`direct`, 8 chunks, in turn",
}


def chunks_table():
    groups = group(load("chunks"), "permille", "place")
    settings = ((10, "same"), (500, "same"), (500, "shifted"), (1000, "shifted"))
    out = []
    for v, name in CHUNK_VERSIONS.items():
        out.append([name, *(ms(median([r for r in groups[s] if r["version"] == v]))
                            for s in settings)])
    return table(["ms", *(f"{pm / 10:.0f}%, {place}" for pm, place in settings)], out, 1)


def chunks_memory_table():
    groups = group(load("chunks_memory"), "permille", "place", "version")
    out = []
    for v, name in CHUNK_VERSIONS.items():
        row = [name]
        for s in ((500, "same"), (1000, "shifted")):
            row += [f"{median(groups[(*s, v)], key) * 1024 / 1e6:.0f}"
                    for key in ("caller_peak_kb", "others_peak_kb")]
        out.append(row)
    return table(["MB", "50%, same: caller", "others (largest)", "100%, shifted: caller",
                  "others (largest)"], out, 1)


def summary():
    rows = load("main")
    out = []
    for net in NET_NAMES:
        for kb in (10, 1000, 64000):
            better = worse = same = 0
            worst = (9.0, None)
            best = (0.0, None)
            for (pm, place), g in group(
                [r for r in rows if r["net"] == net and r["kb"] == kb],
                "permille", "place").items():
                r = ratio(g, "mask", "direct")
                better += r[1] > 1
                worse += r[2] < 1
                same += r[1] <= 1 <= r[2]
                worst = min(worst, (r[0], f"{pm / 10:.0f}%, {place}"))
                best = max(best, (r[0], f"{pm / 10:.0f}%, {place}"))
            out.append([NET_NAMES[net], size_name(kb), better, same, worse,
                        f"{worst[0]:.2f} ({worst[1]})", f"{best[0]:.2f} ({best[1]})"])
    return table(["network", "input", "direct faster", "no difference", "mask faster",
                  "lowest mask / direct", "highest mask / direct"], out, 1)


def verdict(r):
    return 1 if r[1] > 1 else -1 if r[2] < 1 else 0


def compare(first, second):
    """Agreement of the ratios of two sets of runs, for each input size."""
    keys = ("net", "place", "kb", "permille")
    first, second = group(first, *keys), group(second, *keys)
    out = []
    for other in ("mask", "relay"):
        for kb in (10, 1000, 64000):
            changes, same, opposite = [], 0, 0
            for key in (k for k in first if k[2] == kb):
                a, b = ratio(first[key], other, "direct"), ratio(second[key], other, "direct")
                changes.append(abs(b[0] / a[0] - 1) * 100)
                same += verdict(a) == verdict(b)
                opposite += verdict(a) * verdict(b) == -1
            out.append([f"{other} / direct", size_name(kb), f"{np.median(changes):.0f}%",
                        f"{max(changes):.0f}%", f"{same} of {len(changes)}", opposite])
    return table(["ratio", "input", "median change", "largest change", "same conclusion",
                  "opposite conclusion"], out, 1)


def compare_runs(name):
    """Print how well new runs in results/<name> agree with the published ones."""
    folder = ROOT / "results" / name
    if not folder.is_dir():
        raise SystemExit(f"{folder} doesn't exist")
    if (folder / "failed.txt").exists():
        print("some launches failed, see failed.txt\n")
    if (folder / "check.txt").exists():
        print(check_table(folder), "\n")
    if (folder / "main.csv").exists():
        print(compare(load("main"), load("main", folder)), "\n")
    if (folder / "traffic.csv").exists():
        keys = ("localities", "permille", "place", "version")
        old, new = group(load("traffic"), *keys), group(load("traffic", folder), *keys)
        total = [[median(g[k], "caller_received") + median(g[k], "caller_sent") for k in old]
                 for g in (old, new)]
        large = [abs(b / a - 1) for a, b in zip(*total) if a >= 1e6]
        print(f"traffic of the caller: differs by at most {max(large) * 100:.1f}% in the "
              f"{len(large)} combinations with at least 1 MB")


def repeat_table():
    return compare(load("main"), load("main", ROOT / "results" / "repeat"))


BLOCKS = {
    "network": network_table,
    "check": check_table,
    "summary": summary,
    "main-1g-same": lambda: main_table("1G", "same"),
    "main-1g-shifted": lambda: main_table("1G", "shifted"),
    "traffic": traffic_table,
    "memory": memory_table,
    "chunks": chunks_table,
    "chunks-memory": chunks_memory_table,
    "repeat": repeat_table,
}


def main():
    if sys.argv[1:2] == ["--compare"] and len(sys.argv) == 3:
        compare_runs(sys.argv[2])
        return
    if sys.argv[1:] not in ([], ["--check"]):
        raise SystemExit(__doc__)
    changed = []
    used = set()
    for path in (ROOT / "README.md",):
        old = path.read_text()

        def fill(m):
            used.add(m[1])
            return f"<!-- begin {m[1]} -->\n{BLOCKS[m[1]]()}\n<!-- end {m[1]} -->"

        new = re.sub(r"<!-- begin (\S+) -->\n.*?<!-- end \1 -->", fill, old, flags=re.S)
        if new != old:
            changed.append(path.name)
            if "--check" not in sys.argv:
                path.write_text(new)
    unused = set(BLOCKS) - used
    if unused:
        print("not used:", ", ".join(sorted(unused)))
    if "--check" in sys.argv:
        if changed:
            raise SystemExit(f"tables don't match the raw data: {', '.join(changed)}")
        print("all tables match the raw data")
        return
    print("written:", ", ".join(changed) or "no changes")


if __name__ == "__main__":
    main()

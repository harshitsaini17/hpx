#!/usr/bin/env python3
# Copyright (c) 2027 Harshit Saini
# SPDX-License-Identifier: BSL-1.0
#
"""Run the experiments and write the raw data to results/<name>/<experiment>.csv.

usage: STUDY_RESULTS=<name> run.py <copy_if_study binary> [experiment...]

Every pass runs all settings of an experiment once, in a random order, and each
setting in new processes. Failed launches are written to results/<name>/failed.txt,
they are never dropped silently. Existing results are never overwritten. The name is
"raw" by default, and STUDY_PASSES=<n> changes the number of passes.
"""
import itertools
import os
import random
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
RAW = ROOT / "results" / os.environ.get("STUDY_RESULTS", "raw")
NETSIM = ROOT / "scripts" / "netsim.sh"
NETS = {"unlimited": ("0", "0"), "10G": ("50us", "10gbit"), "1G": ("100us", "1gbit")}
PLACES = ("same", "shifted")
PASSES = int(os.environ.get("STUDY_PASSES", 5))
HEADER = (
    "net,cores,threads,pass,version,localities,type,kb,permille,place,seed,round,"
    "ms,caller_received,caller_sent,busiest,all_sent,caller_peak_kb,"
    "others_peak_kb,ok\n"
)


def setting(net="1G", n=4, cores=1, threads=1, **env):
    return {"net": net, "n": n, "cores": cores, "threads": threads, "env": env}


def main_grid():
    for net, kb, pm, place in itertools.product(
        NETS, (10, 1000, 64000), (10, 100, 500, 1000), PLACES
    ):
        yield setting(net, KB=kb, PERMILLE=pm, PLACE=place, ROUNDS=6)


def traffic():  # bytes only, there are more localities than cores
    for n, pm, place in itertools.product((2, 4, 6, 8, 12), (10, 500), PLACES):
        yield setting("unlimited", n, KB=8000 * n, PERMILLE=pm, PLACE=place, ROUNDS=2)


def memory():  # a new process for each version, the peak of the first call
    for v, place in itertools.product(("mask", "relay", "direct"), PLACES):
        yield setting("unlimited", ONLY=v, KB=256000, PERMILLE=500, PLACE=place)


def chunks():  # 16 chunks in each partition
    for pm, place in ((10, "same"), (500, "same"), (500, "shifted"), (1000, "shifted")):
        yield setting("1G", KB=128000, CHUNK_KB=2000, PERMILLE=pm, PLACE=place, ROUNDS=3)


def chunks_memory():
    for v, (pm, place) in itertools.product(
        ("mask", "relay", "direct", "limited", "spread"), ((500, "same"), (1000, "shifted"))
    ):
        yield setting("1G", ONLY=v, KB=256000, CHUNK_KB=4000, PERMILLE=pm, PLACE=place)


EXPERIMENTS = {
    "main": (main_grid, PASSES),
    "traffic": (traffic, min(PASSES, 2)),
    "memory": (memory, PASSES),
    "chunks": (chunks, PASSES),
    "chunks_memory": (chunks_memory, PASSES),
}


def launch(s, program, seed=1, timeout=100):
    env = dict(
        os.environ,
        NETSIM_CORES=str(s["cores"]),
        NETSIM_THREADS=str(s["threads"]),
        NETSIM_TIMEOUT=str(timeout),
        SEED=str(seed),
        **{k: str(v) for k, v in s["env"].items()},
    )
    delay, rate = NETS[s["net"]]
    command = ["bash", str(NETSIM), str(s["n"]), delay, rate, *program]
    done = subprocess.run(command, env=env, capture_output=True, text=True)
    if done.returncode != 0:
        with open(RAW / "failed.txt", "a") as f:
            f.write(f"{s} seed {seed}: exit {done.returncode}\n{done.stdout[-1500:]}\n")
    return done.returncode, done.stdout


def check(binary):
    with open(RAW / "check.txt", "w") as out:
        for n, seed in itertools.product((1, 2, 3, 4), range(1, 11)):
            s = setting("unlimited", n, MODE="check", CASES=30)
            code, text = launch(s, [binary], seed)
            found = re.findall(r"^\[0\] ((?:seed|FAILED) .*)$", text, re.M)
            out.write("\n".join(found or [f"{n} localities, seed {seed}: exit {code}"]))
            out.write("\n")
        # the tests have to notice a wrong result
        s = setting("unlimited", 3, MODE="check", CASES=5, BREAK=1)
        env_failed = RAW / "failed.txt"
        before = env_failed.read_text() if env_failed.exists() else None
        code, text = launch(s, [binary])
        if before is None:
            env_failed.unlink(missing_ok=True)
        else:
            env_failed.write_text(before)
        out.write("deliberate bug: " + re.search(r"\] (seed .*)", text)[1])
        out.write(f", exit {code}\n")


def network():
    with open(RAW / "network.csv", "w") as out:
        out.write("net,rtt_us,gbit_per_s\n")
        for _, net in itertools.product(range(PASSES), NETS):
            program = [sys.executable, "-I", str(ROOT / "scripts" / "netcheck.py")]
            _, text = launch(setting(net, 2), program)
            out.write(f"{net},{re.search(r'NET,(.*)', text)[1]}\n")


def bench(name, binary):
    settings, passes = EXPERIMENTS[name]
    with open(RAW / f"{name}.csv", "w") as out:
        out.write(HEADER)
        for p in range(1, passes + 1):
            order = list(settings())
            random.Random(f"{name}{p}").shuffle(order)
            start = time.time()
            for i, s in enumerate(order):
                s["env"]["MODE"] = "bench"
                _, text = launch(s, [binary], seed=p * 1000 + i)
                for row in re.findall(r"^\[0\] CSV,(.*)$", text, re.M):
                    out.write(f"{s['net']},{s['cores']},{s['threads']},{p},{row}\n")
                out.flush()
            print(f"{name}: pass {p}/{passes}, {time.time() - start:.0f} s", flush=True)


def main():
    binary = str(Path(sys.argv[1]).resolve())
    names = sys.argv[2:] or ["network", "check", *EXPERIMENTS]
    unknown = set(names) - {"network", "check", *EXPERIMENTS}
    if unknown:
        raise SystemExit(f"unknown experiment: {', '.join(sorted(unknown))}")
    files = [RAW / f"{name}.{'txt' if name == 'check' else 'csv'}" for name in names]
    existing = [str(f.relative_to(ROOT)) for f in files if f.exists()]
    if existing:
        raise SystemExit(f"{', '.join(existing)} would be overwritten, choose another "
                         "folder with STUDY_RESULTS=<name>")
    RAW.mkdir(parents=True, exist_ok=True)
    for name in names:
        if name == "network":
            network()
        elif name == "check":
            check(binary)
        else:
            bench(name, binary)
        print(f"{name}: done", flush=True)


if __name__ == "__main__":
    main()

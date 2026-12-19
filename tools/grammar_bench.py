#!/usr/bin/env python3
"""Parse cost of every grammar, in cycles per byte.

    tools/grammar_bench.py keep SNAPSHOT --grammars BUILD [--cursiv BUILD]
    tools/grammar_bench.py run OUT.json --grammars BUILD [--cursiv BUILD] [--base SNAPSHOT]
    tools/grammar_bench.py show OUT.json

`run` measures the `parse+index` stage of each language of a cursiv-grammar
build, on the inputs its CLI test registers, and of the example languages of a
Cursiv build, on a generated corpus. The corpus rate divides total cycles by
total bytes. The paired geometric mean gives each shared grammar equal weight.

Cycle counts move with the machine's load and with the core, so two builds are
only compared within one run: `keep` copies the benches of the build to compare
against, and `run --base` then measures both builds grammar by grammar, one
right after the other on the same CPU, alternating which goes first. Each side
keeps its best pass. Rebuild both sides and refresh the snapshot whenever
the measurement code changes. Run on an idle machine.
"""

import argparse
import json
import math
import os
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
from pathlib import Path

STAGE = "parse+index"
SIDES = ("base", "head")


def cli_tests(build):
    """Each language's bench, relative to the build, and its CLI test's inputs."""
    found = []
    for ctest in sorted(Path(build).glob("languages/*/tests/CTestTestfile.cmake")):
        for line in ctest.read_text().splitlines():
            test = re.match(r'add_test\("([^"]+)_cli_test" "([^"]+)"(.*)\)\s*$', line)
            if not test:
                continue
            bench = Path(re.sub(r"_cli(\.exe)?$", r"_bench\1", test.group(2)))
            inputs = [a for a in re.findall(r'"([^"]*)"', test.group(3)) if os.path.isfile(a)]
            if inputs and bench.is_file():
                found.append((test.group(1), bench.relative_to(Path(build).resolve()), inputs))
    return found


def jobs_of(args):
    """What to run: a name for each row, the bench under its root, its arguments."""
    common = ["--no-lsp", "--no-multi", "--iterations", str(args.iterations)]
    jobs = []
    if args.grammars:
        for name, bench, inputs in cli_tests(args.grammars):
            files = [arg for path in inputs for arg in ("--file", path)]
            jobs.append(("grammars", bench, common + files, name))
    if args.cursiv:
        jobs.append(("cursiv", Path("bench") / "language_bench",
                     common + ["--sizes", args.size], None))
    if not jobs:
        sys.exit("nothing to measure: give --grammars and/or --cursiv")
    return jobs


def measure(command, pin):
    """What one bench run counted for each grammar it read."""
    with tempfile.TemporaryDirectory() as scratch:
        report = Path(scratch) / "bench.json"
        done = subprocess.run(pin + command + ["--json", str(report)],
                              capture_output=True, text=True, check=False)
        if done.returncode != 0 or not report.is_file():
            raise RuntimeError(f"{command[0]}: exit {done.returncode}\n{done.stderr[-400:]}")
        return json.loads(report.read_text())["rows"]


def keep(args):
    roots = {"grammars": args.grammars, "cursiv": args.cursiv}
    for kind, bench, _, _ in jobs_of(args):
        target = Path(args.snapshot) / kind / bench
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(Path(roots[kind]).resolve() / bench, target)
    print(f"benches kept in {args.snapshot}")


def run(args):
    pin = ["taskset", "-c", str(args.cpu)] if shutil.which("taskset") else []
    roots = {"head": {"grammars": args.grammars, "cursiv": args.cursiv}}
    if args.base:
        roots["base"] = {kind: str(Path(args.base) / kind) for kind in ("grammars", "cursiv")}
    sides = [side for side in SIDES if side in roots]
    best = {side: {} for side in sides}
    jobs = jobs_of(args)
    for turn in range(args.passes):
        for kind, bench, arguments, name in jobs:
            order = sides if turn % 2 == 0 else sides[::-1]
            for side in order:
                executable = Path(roots[side][kind]).resolve() / bench
                if not executable.is_file():
                    continue
                totals = {}
                for row in measure([str(executable)] + arguments, pin):
                    perf = (row.get("perf") or {}).get(STAGE)
                    if not perf:
                        sys.exit(f"{executable}: no cycle counts; the bench needs hardware counters")
                    total = totals.setdefault(name or "example/" + row["language"],
                                              {"bytes": 0, "cycles": 0, "instructions": 0})
                    total["bytes"] += row["bytes"]
                    total["cycles"] += perf["cycles"]
                    total["instructions"] += perf["instructions"]
                for grammar, total in totals.items():
                    if grammar not in best[side] or total["cycles"] < best[side][grammar]["cycles"]:
                        best[side][grammar] = total
        print(f"pass {turn + 1}/{args.passes}", file=sys.stderr)
    Path(args.out).write_text(json.dumps({"stage": STAGE, **best}, indent=1) + "\n")
    report(best, args)


def per_byte(grammars, counter="cycles"):
    return {name: g[counter] / g["bytes"] for name, g in grammars.items()}


def summary(grammars):
    per = per_byte(grammars)
    cycles = sum(g["cycles"] for g in grammars.values())
    size = sum(g["bytes"] for g in grammars.values())
    values = list(per.values())
    return per, {
        "corpus": cycles / size,
        "deviation": statistics.stdev(values) if len(values) > 1 else 0.0,
        "min": min(values), "least": min(per, key=per.get),
        "max": max(values), "most": max(per, key=per.get),
        "median": statistics.median(values),
        "geomean": statistics.geometric_mean(values),
    }


ROWS = (("corpus", "total cycles / total bytes"), ("deviation", "standard deviation"), ("min", "min"),
        ("max", "max"), ("median", "median"), ("geomean", "geometric mean"))


def report(best, args):
    head = best["head"]
    if "base" not in best:
        cycles, stats = summary(head)
        instructions = per_byte(head, "instructions")
        print(f"{'grammar':28s} {'bytes':>9s} {'cycles/B':>10s} {'instr/B':>10s}")
        for name in sorted(cycles, key=cycles.get, reverse=True):
            print(f"{name:28s} {head[name]['bytes']:9d} {cycles[name]:10.2f} {instructions[name]:10.2f}")
        print(f"\n{len(cycles)} grammars, cycles/B:")
        for key, label in ROWS:
            print(f"  {label:27s} {stats[key]:10.2f}")
        print(f"  min is {stats['least']}, max is {stats['most']}")
        return
    shared = sorted(set(best["base"]) & set(head))
    if not shared:
        sys.exit("the two builds share no grammar")
    b, before = summary({n: best["base"][n] for n in shared})
    h, after = summary({n: head[n] for n in shared})
    print(f"{len(shared)} grammars, cycles/B{'':10s} {'base':>10s} {'head':>10s} {'change':>8s}")
    for key, label in ROWS:
        change = 100 * (after[key] / before[key] - 1) if before[key] else 0.0
        print(f"  {label:27s} {before[key]:10.2f} {after[key]:10.2f} {change:+7.1f}%")
    print(f"  min is {after['least']}, max is {after['most']}")
    ratio = {n: h[n] / b[n] for n in shared}
    paired = statistics.geometric_mean(ratio.values())
    print(f"  grammar by grammar, head costs {100 * (paired - 1):+.1f}% (geometric mean of the ratios)")
    moved = [n for n in shared if abs(ratio[n] - 1) * 100 >= args.threshold]
    for title, names in (("slower", [n for n in moved if ratio[n] > 1]),
                         ("faster", [n for n in moved if ratio[n] < 1])):
        names.sort(key=lambda n: abs(math.log(ratio[n])), reverse=True)
        print(f"\n{len(names)} {title} by {args.threshold:g}% or more")
        for n in names[:args.most]:
            print(f"  {n:28s} {b[n]:10.2f} {h[n]:10.2f} {100 * (ratio[n] - 1):+7.1f}%")
    only = sorted(set(best["base"]) ^ set(head))
    if only:
        print(f"\nin one build only: {', '.join(only)}")


def show(args):
    best = json.loads(Path(args.out).read_text())
    report({side: best[side] for side in SIDES if side in best}, args)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    commands = parser.add_subparsers(dest="command", required=True)

    def builds(command):
        command.add_argument("--grammars", help="a cursiv-grammar build with its `bench` target built")
        command.add_argument("--cursiv", help="a Cursiv build with `language_bench` built")
        command.add_argument("--iterations", type=int, default=20, help="iterations of each run")
        command.add_argument("--size", default="64K", help="size of the examples' generated corpus")

    def listing(command):
        command.add_argument("--threshold", type=float, default=2.0,
                             help="the smallest change of a grammar listed, in percent")
        command.add_argument("--most", type=int, default=25, help="how many grammars each list shows")

    kept = commands.add_parser("keep", help="copy a build's benches to compare against later")
    kept.add_argument("snapshot", help="the directory the benches are copied to")
    builds(kept)
    kept.set_defaults(act=keep)
    one = commands.add_parser("run", help="measure every grammar")
    one.add_argument("out", help="where the run is written, as JSON")
    builds(one)
    one.add_argument("--base", help="benches kept from the build to compare against")
    one.add_argument("--passes", type=int, default=3, help="runs of each bench; the best is kept")
    one.add_argument("--cpu", type=int, default=0, help="the CPU the benches are pinned to")
    listing(one)
    one.set_defaults(act=run)
    shown = commands.add_parser("show", help="print a run again")
    shown.add_argument("out")
    listing(shown)
    shown.set_defaults(act=show)
    args = parser.parse_args()
    args.act(args)


if __name__ == "__main__":
    main()

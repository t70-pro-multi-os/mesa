#!/usr/bin/env python3
# Copyright © 2026 lexia lim
# SPDX-License-Identifier: MIT
"""Compare two pan-shaderdb runs (for example PAN_USE_KRAID=all against
PAN_USE_KRAID=none) shader by shader:

    shaderdb-compare.py BEFORE.tsv AFTER.tsv [--top N] [--markdown]

For every stage it prints, over the shaders both runs compiled:
  - the totals of instructions, cycles, code size, registers, spills,
    fills and spill cost, and their change in percent;
  - how many shaders got better (helped) and worse (hurt) for each;
  - how many shaders lost or gained occupancy (threads), and how many need
    more than 32 registers (half occupancy on Valhall);
then the compile time per file (link and first draw), the files only one
run compiled, and the N shaders with the biggest instruction count and
register count changes.

"Better" is lower for every statistic except threads.
"""

import argparse
import collections
import statistics
import sys

FIELDS = [
    "instrs", "cycles", "fma", "cvt", "sfu", "alu", "v", "t", "ls",
    "code_size", "constant_data", "threads", "loops", "spills", "fills",
    "spill_cost", "registers", "uniforms",
]
REPORT = [
    "instrs", "cycles", "fma", "cvt", "sfu", "alu", "ls", "code_size",
    "registers", "uniforms", "spills", "fills", "spill_cost",
]
STAGE_NAMES = {
    "MESA_SHADER_POSITION": "position",
    "MESA_SHADER_VERTEX": "vertex",
    "MESA_SHADER_FRAGMENT": "fragment",
    "MESA_SHADER_COMPUTE": "compute",
}


class Run:
    def __init__(self, path):
        # (file, stage, n-th report of that stage in the file) -> stats
        self.shaders = {}
        self.time = {}
        self.failed = {}
        seen = collections.Counter()
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f:
                parts = line.rstrip("\n").split("\t")
                if len(parts) < 3:
                    continue
                name, kind = parts[0], parts[1]
                if kind == "TIME":
                    self.time[name] = (int(parts[2]), int(parts[3]))
                elif kind in ("SKIP", "ERROR", "CRASH"):
                    self.failed[name] = kind + " " + " ".join(parts[2:])
                elif len(parts) == 2 + len(FIELDS):
                    stage = STAGE_NAMES.get(kind, kind)
                    seen[(name, stage)] += 1
                    key = (name, stage, seen[(name, stage)])
                    self.shaders[key] = dict(
                        zip(FIELDS, (float(x) for x in parts[2:])))


def pct(before, after):
    if before == 0:
        return "n/a" if after else "0.0%"
    return "%+.1f%%" % (100.0 * (after - before) / before)


def fmt(x):
    return "%d" % x if x == int(x) else "%.2f" % x


def table(rows, header, markdown):
    if markdown:
        out = ["| " + " | ".join(header) + " |",
               "|" + "|".join("---" for _ in header) + "|"]
        out += ["| " + " | ".join(r) + " |" for r in rows]
        return "\n".join(out)
    widths = [max(len(str(c)) for c in col) for col in zip(header, *rows)]
    line = lambda r: "  ".join(str(c).rjust(w) for c, w in zip(r, widths))
    return "\n".join([line(header)] + [line(r) for r in rows])


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("before")
    ap.add_argument("after")
    ap.add_argument("--top", type=int, default=10)
    ap.add_argument("--markdown", action="store_true")
    args = ap.parse_args()

    a, b = Run(args.before), Run(args.after)
    common = sorted(set(a.shaders) & set(b.shaders))
    by_stage = collections.defaultdict(list)
    for key in common:
        by_stage[key[1]].append(key)

    print("%s -> %s: %d shader(s) in both runs" %
          (args.before, args.after, len(common)))
    print()

    for stage in sorted(by_stage):
        keys = by_stage[stage]
        print("== %s: %d shader(s) from %d file(s)" %
              (stage, len(keys), len({k[0] for k in keys})))
        rows = []
        for field in REPORT:
            tb = sum(a.shaders[k][field] for k in keys)
            ta = sum(b.shaders[k][field] for k in keys)
            helped = sum(1 for k in keys
                         if b.shaders[k][field] < a.shaders[k][field])
            hurt = sum(1 for k in keys
                       if b.shaders[k][field] > a.shaders[k][field])
            rows.append([field, fmt(tb), fmt(ta), pct(tb, ta),
                         str(helped), str(hurt)])
        print(table(rows, ["stat", "before", "after", "change", "helped",
                           "hurt"], args.markdown))

        lost = sum(1 for k in keys
                   if b.shaders[k]["threads"] < a.shaders[k]["threads"])
        gained = sum(1 for k in keys
                     if b.shaders[k]["threads"] > a.shaders[k]["threads"])
        over_b = sum(1 for k in keys if a.shaders[k]["registers"] > 32)
        over_a = sum(1 for k in keys if b.shaders[k]["registers"] > 32)
        spill_b = sum(1 for k in keys if a.shaders[k]["spills"] +
                      a.shaders[k]["fills"] > 0)
        spill_a = sum(1 for k in keys if b.shaders[k]["spills"] +
                      b.shaders[k]["fills"] > 0)
        print("threads: %d shader(s) lost occupancy, %d gained; "
              "more than 32 registers: %d before, %d after; "
              "shaders with spills or fills: %d before, %d after" %
              (lost, gained, over_b, over_a, spill_b, spill_a))
        print()

    files = sorted(set(a.time) & set(b.time))
    if files:
        lb = [a.time[f][0] / 1e6 for f in files]
        la = [b.time[f][0] / 1e6 for f in files]
        db = [a.time[f][1] / 1e6 for f in files]
        da = [b.time[f][1] / 1e6 for f in files]
        ratio = [y / x for x, y in zip(lb, la) if x > 0]
        print("== compile time, %d file(s) (ms)" % len(files))
        rows = [
            ["link total", "%.1f" % sum(lb), "%.1f" % sum(la),
             pct(sum(lb), sum(la))],
            ["link median", "%.2f" % statistics.median(lb),
             "%.2f" % statistics.median(la),
             pct(statistics.median(lb), statistics.median(la))],
            ["link max", "%.1f" % max(lb), "%.1f" % max(la),
             pct(max(lb), max(la))],
            ["first draw total", "%.1f" % sum(db), "%.1f" % sum(da),
             pct(sum(db), sum(da))],
        ]
        print(table(rows, ["", "before", "after", "change"], args.markdown))
        if ratio:
            print("per-file link time ratio after/before: median %.2f, "
                  "90th percentile %.2f" %
                  (statistics.median(ratio),
                   sorted(ratio)[int(0.9 * (len(ratio) - 1))]))
        print()

    only_a = sorted(set(a.time) - set(b.time))
    only_b = sorted(set(b.time) - set(a.time))
    if only_a or only_b:
        print("== compiled by one run only")
        for f in only_a:
            print("before only: %s (after: %s)" % (f, b.failed.get(f, "?")))
        for f in only_b:
            print("after only: %s (before: %s)" % (f, a.failed.get(f, "?")))
        print()

    for field in ("instrs", "registers", "cycles"):
        if args.top <= 0 or not common:
            break
        delta = sorted(common, key=lambda k: b.shaders[k][field] -
                       a.shaders[k][field])
        print("== largest %s changes" % field)
        if len(delta) > 2 * args.top:
            delta = delta[:args.top] + delta[-args.top:]
        rows = []
        for k in delta:
            d = b.shaders[k][field] - a.shaders[k][field]
            if d == 0:
                continue
            rows.append([k[0], k[1], fmt(a.shaders[k][field]),
                         fmt(b.shaders[k][field]), fmt(d)])
        print(table(rows, ["file", "stage", "before", "after", "delta"],
                    args.markdown))
        print()


if __name__ == "__main__":
    sys.exit(main())

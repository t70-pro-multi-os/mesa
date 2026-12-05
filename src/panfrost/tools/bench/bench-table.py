#!/usr/bin/env python3
# Copyright © 2026 lexia lim
# SPDX-License-Identifier: MIT
"""Print the JSON lines of pvk-recbench or pgl-frames as a table:

    bench-table.py [--cols A,B,...] [--against OLD.json] [--markdown] RUN.json

Nested objects are flattened with dots (ioctls_per_frame.SUBMIT). Without
--cols, the columns are the numbers every record has. With --against, each
number is followed by its change from the record of the same case (or
scene) in OLD.json.
"""

import argparse
import json
import sys


def flatten(obj, prefix=""):
    out = {}
    for k, v in obj.items():
        name = prefix + k
        if isinstance(v, dict):
            out.update(flatten(v, name + "."))
        else:
            out[name] = v
    return out


def load(path):
    records = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line.startswith("{"):
                continue
            rec = flatten(json.loads(line))
            if "case" in rec or "scene" in rec:
                records.append(rec)
    return records


def key(rec):
    return rec.get("case", rec.get("scene"))


def fmt(v):
    if isinstance(v, float):
        return "%.3g" % v if abs(v) < 100 else "%.0f" % v
    return str(v)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("run")
    ap.add_argument("--cols")
    ap.add_argument("--against")
    ap.add_argument("--markdown", action="store_true")
    args = ap.parse_args()

    recs = load(args.run)
    if not recs:
        print("no records in %s" % args.run, file=sys.stderr)
        return 1
    old = {key(r): r for r in load(args.against)} if args.against else {}

    if args.cols:
        cols = args.cols.split(",")
    else:
        cols = [c for c in recs[0]
                if isinstance(recs[0][c], (int, float)) and
                all(c in r for r in recs)]

    header = ["case"] + cols
    rows = []
    for r in recs:
        row = [str(key(r))]
        for c in cols:
            v = r.get(c, "")
            cell = fmt(v)
            o = old.get(key(r), {}).get(c)
            if isinstance(v, (int, float)) and isinstance(o, (int, float)):
                cell += " (%s)" % ("%+.0f%%" % (100.0 * (v - o) / o)
                                   if o else "%+g" % (v - o))
            row.append(cell)
        rows.append(row)

    if args.markdown:
        print("| " + " | ".join(header) + " |")
        print("|" + "|".join("---" for _ in header) + "|")
        for row in rows:
            print("| " + " | ".join(row) + " |")
    else:
        widths = [max(len(x) for x in col) for col in zip(header, *rows)]
        for row in [header] + rows:
            print("  ".join(x.rjust(w) for x, w in zip(row, widths)))
    return 0


if __name__ == "__main__":
    sys.exit(main())

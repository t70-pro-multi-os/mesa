#!/usr/bin/env python3
# imgls.py <ext image>: every path of the image as "path<TAB>mode<TAB>uid<TAB>gid<TAB>size",
# read with debugfs (no mount), breadth first, one debugfs run per level.
import subprocess, sys, tempfile, os
img = sys.argv[1]
level = ["/"]
rows = []
while level:
    with tempfile.NamedTemporaryFile("w", suffix=".cmd", delete=False) as f:
        for d in level:
            f.write("ls -p \"%s\"\n" % d)
        name = f.name
    out = subprocess.run(["debugfs", "-f", name, img], capture_output=True, text=True, errors="surrogateescape").stdout
    os.unlink(name)
    nxt = []
    cur = None
    for line in out.splitlines():
        if line.startswith("debugfs: ls -p "):
            cur = line[len("debugfs: ls -p "):].strip().strip("\"")
            continue
        if not line.startswith("/") or cur is None:
            continue
        p = line.split("/")
        # /inode/mode/uid/gid/name/size/
        if len(p) < 7:
            continue
        ino, mode, uid, gid, nm, size = p[1], p[2], p[3], p[4], "/".join(p[5:-2]), p[-2]
        if nm in (".", "..") or ino == "0":
            continue
        path = (cur.rstrip("/") + "/" + nm)
        rows.append((path, mode, uid, gid, size if mode[:2] != "04" else ""))
        if mode.startswith("04"):
            nxt.append(path)
    level = nxt
for r in sorted(rows):
    print("\t".join(r))

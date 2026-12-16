#!/usr/bin/env python3
"""Print the /nix/store paths a tests build names only in UTF-16 strings (QStringLiteral), which Nix's
reference scanner can't see, so they are missing from its closure on machines that didn't build it.
  utf16-store-refs.py TESTS_STORE_PATH   (run where the build is, e.g. the cloud builder)
Prints one top-level store path per line, only those not already in the closure."""
import os, re, subprocess, sys

tests = sys.argv[1]
if not os.path.isdir(tests):
    sys.exit(f"utf16-store-refs: {tests} is not a directory")
pat = re.compile(rb"/\x00n\x00i\x00x\x00/\x00s\x00t\x00o\x00r\x00e\x00/\x00(?:[0-9a-z]\x00){32}-\x00(?:[-+._?=0-9a-zA-Z]\x00)+")
found = set()
for root, _, files in os.walk(tests):
    for f in files:
        p = os.path.join(root, f)
        if os.path.islink(p) or not os.path.isfile(p):
            continue
        with open(p, "rb") as fh:
            data = fh.read()
        for m in pat.findall(data):
            path = m.decode("utf-16-le")
            found.add("/".join(path.split("/")[:4]))
# check=True: a failed closure query must fail the scan, never look like "nothing missing".
closure = set(subprocess.run(["nix-store", "-qR", tests], capture_output=True, text=True, check=True).stdout.split())
for p in sorted(found - closure):
    if os.path.exists(p):
        print(p)

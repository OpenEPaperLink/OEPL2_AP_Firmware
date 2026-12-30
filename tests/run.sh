#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
# All host tests, each test in its own process, as many at a time as there are processors (at most 8).
# Usage: [OEPL2_COORDINATOR=<path>] [PYTHON=<python with cryptography, pyserial>] tests/run.sh [name part]
cd "$(dirname "$0")" || exit 1
PYTHON=${PYTHON:-python3}; export PYTHON PYTHONDONTWRITEBYTECODE=1
n=$(nproc); [ "$n" -gt 8 ] && n=8
"$PYTHON" - "$1" <<'PY' | xargs -P "$n" -I{} sh -c 'o=$("$PYTHON" {} 2>&1) && echo "ok   {}" || { echo "FAIL {}"; echo "$o" | tail -40; exit 1; }'
import re, sys, glob
for f in sorted(glob.glob("test_*.py")):
    cls, base, tests = None, {}, {}
    for l in open(f):
        if m := re.match(r"class (\w+)\((\w+(?:\.\w+)?)\)", l):
            cls = m[1]; base[cls] = m[2]; tests[cls] = list(tests.get(m[2], []))
        elif (m := re.match(r"    def (test_\w+)", l)) and cls:
            tests[cls].append(m[1])
    for c, ts in tests.items():
        for t in ts:
            if sys.argv[1] in f + c + "." + t:
                print(f, c + "." + t)
PY

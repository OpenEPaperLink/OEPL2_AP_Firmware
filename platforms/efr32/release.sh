#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
# Build every EFR32 board and put the release files in dist/ (CI uploads them as release assets):
#   oepl2-ap-<chip>-<link>-<version>.bin           update image (over the coordinator link)
#   oepl2-ap-<chip>-<link>-<version>-full.gbl      recovery over the UART (Gecko bootloader, XMODEM)
#   oepl2-ap-<chip>-<link>-<version>-factory.hex   first install with a debug probe
#   manifest.json                                  these files' entries (CI merges it with the ESP32 one)
# Needs SLC, SISDK and GCC_DIR as for build.py (tools.sh fetches them).
set -e
cd "$(dirname "$0")"
[ "${SKIP_BUILD:-0}" = 1 ] || python3 build.py
rm -rf dist && mkdir -p dist
python3 - <<'PY'
import glob, hashlib, json, os, re
files = []
for p in sorted(glob.glob("out/*/oepl2-ap-*")):
    name = os.path.basename(p)
    m = re.fullmatch(r"oepl2-ap-(mg2[14])-(.+)-([0-9a-f]{4})(\.bin|-full\.gbl|-factory\.hex)", name)
    if not m:
        continue
    chip, link, ver, end = m.groups()
    data = open(p, "rb").read()
    open(os.path.join("dist", name), "wb").write(data)
    e = {"url": name, "sha256": hashlib.sha256(data).hexdigest(), "size": len(data), "kind": "ap", "chip": chip,
         "link": link, "version": ver.upper()}
    if end != ".bin":
        e["full"] = True  # not for the coordinator link
    files.append(e)
assert files, "no EFR32 files in out/"
json.dump({"schema": 1, "files": files, "notes": ""}, open("dist/manifest.json", "w"), indent=1)
print("\n".join("%s  %d bytes" % (f["url"], f["size"]) for f in files))
PY

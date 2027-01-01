#!/bin/bash
# Build the S3 firmware for every board (PlatformIO) and add it to a dist folder and its manifest.json, as kind
# "bridge" (oepl2-bridge-s3-<board>-<version>.bin). It needs ../esp32/build-c6u (the C6 image the S3 carries: run
# ../esp32/release.sh or build.sh c6u first). DIST: the folder, relative to this one (default ../esp32/dist, whose
# manifest it extends; CI: dist, merged by the release job). PIO=path/to/pio if pio is not on PATH.
set -e
cd "$(dirname "$0")"
${PIO:-pio} run
DIST=${DIST:-../esp32/dist} python3 - <<'PY'
import hashlib, json, os, re
dist = os.environ["DIST"]
os.makedirs(dist, exist_ok=True)
mp = os.path.join(dist, "manifest.json")
man = json.load(open(mp)) if os.path.exists(mp) else {"files": []}
for env in sorted(os.listdir(".pio/build")):
    p = os.path.join(".pio/build", env, "firmware.bin")
    if not os.path.exists(p):
        continue
    b = open(p, "rb").read()
    m = re.search(rb"OEPL2-BRIDGE/(s3)/([a-z0-9-]+)/([0-9a-f]{4})\0", b)
    chip, board, ver = (x.decode() for x in m.groups())
    name = "oepl2-bridge-%s-%s-%s.bin" % (chip, board, ver)
    open(os.path.join(dist, name), "wb").write(b)
    man["files"].append({"url": name, "sha256": hashlib.sha256(b).hexdigest(), "size": len(b), "kind": "bridge",
                         "chip": chip, "link": board, "version": ver.upper()})
    print("%s  %d bytes" % (name, len(b)))
json.dump(man, open(mp, "w"), indent=1)
PY

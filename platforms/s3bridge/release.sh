#!/bin/bash
# Build the S3 firmware for every board (PlatformIO) and add it to ../esp32/dist and its manifest.json, as kind
# "bridge" (oepl2-bridge-s3-<board>-<version>.bin). Run after ../esp32/release.sh: it needs build-c6u (the C6 image
# the S3 carries) and the manifest. PIO=path/to/pio if pio is not on PATH.
set -e
cd "$(dirname "$0")"
${PIO:-pio} run
python3 - <<'PY'
import hashlib, json, os, re
man = json.load(open("../esp32/dist/manifest.json"))
for env in sorted(os.listdir(".pio/build")):
    p = os.path.join(".pio/build", env, "firmware.bin")
    if not os.path.exists(p):
        continue
    b = open(p, "rb").read()
    m = re.search(rb"OEPL2-BRIDGE/(s3)/([a-z0-9-]+)/([0-9a-f]{4})\0", b)
    chip, board, ver = (x.decode() for x in m.groups())
    name = "oepl2-bridge-%s-%s-%s.bin" % (chip, board, ver)
    open(os.path.join("../esp32/dist", name), "wb").write(b)
    man["files"].append({"url": name, "sha256": hashlib.sha256(b).hexdigest(), "size": len(b), "kind": "bridge",
                         "chip": chip, "link": board, "version": ver.upper()})
    print("%s  %d bytes" % (name, len(b)))
json.dump(man, open("../esp32/dist/manifest.json", "w"), indent=1)
PY

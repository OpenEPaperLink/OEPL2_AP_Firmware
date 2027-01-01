#!/bin/bash
# Build both APs and put the release files in dist/ (CI uploads them as release assets):
#   oepl2-ap-<chip>-<link>-<version>.bin        update image (over the coordinator link)
#   oepl2-ap-<chip>-<link>-<version>-full.bin   bootloader + partitions + app from 0x0 (a blank device, over USB)
#   manifest.json                               the release manifest (OEPL2_Protocol spec/10-firmware-update.md)
set -e
cd "$(dirname "$0")"
[ "${SKIP_BUILD:-0}" = 1 ] || ./build.sh
rm -rf dist && mkdir -p dist
python3 - <<'PY'
import hashlib, json, os, re
files = []
for t in ("c6", "c6u", "h2"):
    b = "build-%s" % t
    app = open(os.path.join(b, "oepl2_ap.bin"), "rb").read()
    m = re.search(rb"OEPL2-AP/([a-z0-9]+)/([a-z0-9-]+)/([0-9a-f]{4})\0", app)
    chip, link, ver = (x.decode() for x in m.groups())
    # the full image: every file of flasher_args.json at its offset, gaps as erased flash (FF)
    fa = json.load(open(os.path.join(b, "flasher_args.json")))
    parts = sorted((int(o, 16), open(os.path.join(b, p), "rb").read()) for o, p in fa["flash_files"].items())
    full = bytearray(b"\xff" * max(o + len(d) for o, d in parts))
    for o, d in parts:
        full[o:o + len(d)] = d
    base = "oepl2-ap-%s-%s-%s" % (chip, link, ver)
    for name, data, is_full in ((base + ".bin", app, False), (base + "-full.bin", bytes(full), True)):
        open(os.path.join("dist", name), "wb").write(data)
        e = {"url": name, "sha256": hashlib.sha256(data).hexdigest(), "size": len(data), "kind": "ap", "chip": chip,
             "link": link, "version": ver.upper()}
        if is_full:
            e["full"] = True
        files.append(e)
notes = os.environ.get("RELEASE_NOTES", "")
json.dump({"schema": 1, "files": files, "notes": notes}, open("dist/manifest.json", "w"), indent=1)
print("\n".join("%s  %d bytes" % (f["url"], f["size"]) for f in files))
PY

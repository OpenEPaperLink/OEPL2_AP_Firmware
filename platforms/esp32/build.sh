#!/bin/bash
# Build the AP firmware for c6, c6u (the C6 of an S3+C6 AP, linked over UART1) and/or h2 (default all). Needs ESP-IDF 6.1 (idf.py on PATH, or IDF_PATH set).
#   ./build.sh            all
#   ./build.sh h2         one
set -e
cd "$(dirname "$0")"
if ! command -v idf.py >/dev/null; then
  [ -n "$IDF_PATH" ] || { echo "ESP-IDF not found: run '. \$IDF_PATH/export.sh' first"; exit 1; }
  . "$IDF_PATH/export.sh" >/dev/null
fi
rc=0
for t in ${@:-c6 c6u h2}; do
  if idf.py -B build-$t -D SDKCONFIG=sdkconfig.$t build > build-$t.log 2>&1; then
    echo "$t: OK, $(stat -c %s build-$t/oepl2_ap.bin) bytes"
    grep -E "/(main|core)/.*warning" build-$t.log | sed 's/^/  /' || true
  else
    rc=1; echo "$t: FAILED (build-$t.log)"; grep -E "error|/(main|core)/.*warning" build-$t.log | head -30
  fi
done
exit $rc

# PlatformIO pre-script: copy the C6 image (build c6u of platforms/esp32) next to this project, for embed_files.
# Build it first: ../esp32/build.sh c6u
import os, shutil
Import("env")  # noqa: F821 (PlatformIO)
proj = env.subst("$PROJECT_DIR")  # noqa: F821
src = os.path.normpath(os.path.join(proj, "..", "esp32", "build-c6u"))
dst = os.path.join(proj, "c6")
files = {"bootloader.bin": "bootloader/bootloader.bin", "partition-table.bin": "partition_table/partition-table.bin",
         "ota_data_initial.bin": "ota_data_initial.bin", "oepl2_ap.bin": "oepl2_ap.bin"}
os.makedirs(dst, exist_ok=True)
for name, rel in files.items():
    p = os.path.join(src, rel)
    if not os.path.exists(p):
        raise SystemExit("C6 image missing: %s (build it: ../esp32/build.sh c6u)" % p)
    shutil.copyfile(p, os.path.join(dst, name))

# Releases

## Versions

The version is `AP_FW_VERSION` in `platforms/esp32/main/ap.h` (2 bytes, written as 4 hex digits, for example `030C`),
with `AP_FW_VERSION_STR` in lower case next to it. It is part of the firmware marker `OEPL2-AP/<chip>/<link>/<version>`,
which the coordinator reads from an image.

## Making a release

1. Bump `AP_FW_VERSION` and `AP_FW_VERSION_STR` in `ap.h`.
2. Add a section for the version to [CHANGELOG.md](../CHANGELOG.md): `## 030D`, then what changed.
3. Commit, then tag and push: `git tag v030D && git push origin v030D`.

The [build workflow](../.github/workflows/build.yml) then builds both chips, checks that the tag matches `ap.h`, and
publishes a release with the version's changelog section as its notes.

## Release files

| file | what |
|---|---|
| `oepl2-ap-<chip>-<link>-<version>.bin` | the update image, sent over the coordinator link |
| `oepl2-ap-<chip>-<link>-<version>-full.bin` | bootloader, partition table and app from address 0, for a blank device |
| `manifest.json` | the release manifest ([OEPL2_Protocol spec/10](https://github.com/OpenEPaperLink/OEPL2_Protocol/blob/main/spec/10-firmware-update.md#release-manifest)) |

A coordinator with this repository among its firmware sources (*Settings → Firmware sources*) lists new releases in its
firmware library.

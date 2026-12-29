# OEPL2 access point firmware

The radio between an [OEPL2](https://github.com/OpenEPaperLink/OEPL2_Protocol) coordinator and its e-paper tags. An
access point (AP) answers the tags itself (check-ins, discovery, image bursts, pairing), from keys and data the
coordinator pushes to it in advance, so a tag's radio is on for only a few milliseconds per check-in.

Designed by **Jelmer Bruijn ([jjwbruijn](https://github.com/jjwbruijn))** and **Claude** (Anthropic).

| | |
|---|---|
| **Hardware** | ESP32-C6 or ESP32-H2 boards with a native USB port |
| **Link to the coordinator** | USB serial (default), UART, or TCP through a TCP-to-UART bridge |
| **Radio** | IEEE 802.15.4, channel 15, 20, 25 or 26 (set by the coordinator) |
| **Current version** | 030C ([CHANGELOG.md](CHANGELOG.md)) |

## Using it

You don't need to build anything:
1. Install the [coordinator](https://github.com/OpenEPaperLink/OEPL2_Coordinator).
2. Plug in a board, then in the web UI *Access points → Add access point → Flash a device*: the coordinator writes the
   firmware (from this repository's [releases](https://github.com/OpenEPaperLink/OEPL2_AP_Firmware/releases)) and sets
   the board up as an AP.
3. Later updates go over the link, from *Access points → Firmware…*, with automatic rollback.

The user guide: [Access points](https://github.com/OpenEPaperLink/OEPL2_Protocol/blob/main/docs/access-points.md).

To flash by hand instead: `esptool.py --chip esp32c6 write_flash 0x0 oepl2-ap-c6-usb-030c-full.bin` (or `esp32h2`
with the h2 file), then add the board in the coordinator with *USB (set up)*.

## The repository

| path | what |
|---|---|
| [platforms/esp32/](platforms/esp32/) | the ESP-IDF project for the ESP32-C6 and ESP32-H2 |
| [docs/architecture.md](docs/architecture.md) | how the firmware works: tasks, tag table, chunk cache, pacing, the link |
| [docs/building.md](docs/building.md) | building, flashing, configuration (UART link, OEPL1 bridge) |
| [docs/releases.md](docs/releases.md) | versions, release files, how a release is made |
| [docs/measurements.md](docs/measurements.md) | what was measured, and the decisions it led to |
| [docs/oepl1-bridge.md](docs/oepl1-bridge.md) | the OEPL1 bridge in the AP |

The protocol it speaks (tag <-> AP and coordinator <-> AP) is specified in
[OEPL2_Protocol](https://github.com/OpenEPaperLink/OEPL2_Protocol/tree/main/spec).

More platforms (for example Silicon Labs EFR32) will get their own folder under `platforms/`; the platform-independent
engine will then move to a shared `core/`.

## Bugs

Open an [issue](https://github.com/OpenEPaperLink/OEPL2_AP_Firmware/issues/new/choose). The form asks for the
coordinator's debug bundle, the AP's statistics and, if you can, its UART log.

## License

GPL-3.0-or-later with an additional permission for the vendors' radio libraries
([LICENSE](LICENSE), [LICENSE-EXCEPTION.md](LICENSE-EXCEPTION.md)): commercial use is allowed, and changes to this
firmware stay open. See [AUTHORS.md](AUTHORS.md).

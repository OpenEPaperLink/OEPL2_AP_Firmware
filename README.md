# OEPL2 access point firmware

The radio between an [OEPL2](https://github.com/OpenEPaperLink/OEPL2_Protocol) coordinator and its e-paper tags. An
access point (AP) answers the tags itself (check-ins, discovery, image bursts, pairing), from keys and data the
coordinator pushes to it in advance, so a tag's radio is on for only a few milliseconds per check-in.

Designed by **Jelmer Bruijn ([jjwbruijn](https://github.com/jjwbruijn))** and **Claude** (Anthropic).

| | |
|---|---|
| **Hardware** | ESP32-C6 or ESP32-H2 boards with a native USB port; OEPL1 access points with an ESP32-S3 and an ESP32-C6 (the yellow AP, Mini AP v4, C6 Nano AP: [platforms/s3bridge](platforms/s3bridge/README.md)); EFR32MG24 and EFR32MG21: **experimental** ([limits](platforms/efr32/README.md#experimental)) |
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
| [core/](core/) | the access point itself, shared by every platform |
| [platforms/esp32/](platforms/esp32/) | the ESP-IDF project for the ESP32-C6 and ESP32-H2 |
| [platforms/efr32/](platforms/efr32/) | Silicon Labs EFR32MG24 and EFR32MG21 (experimental): Seeed XIAO MG24, Sonoff ZB-GW03 |
| [platforms/s3bridge/](platforms/s3bridge/) | the ESP32-S3 side of an OEPL1 S3+C6 access point moved to OEPL2 (WiFi, TCP bridge to the C6, its screen): the yellow AP, Mini AP v4, C6 Nano AP |
| [tests/](tests/) | tests that run the core on a PC, against the coordinator's code |
| [docs/features.md](docs/features.md) | every feature, and which platform has it |
| [docs/porting.md](docs/porting.md) | how the core and a platform fit together, adding a platform or a board |
| [docs/architecture.md](docs/architecture.md) | how the firmware works: tasks, tag table, chunk cache, pacing, the link |
| [docs/building.md](docs/building.md) | building, flashing, configuration (UART link, OEPL1 bridge) |
| [docs/releases.md](docs/releases.md) | versions, release files, how a release is made |
| [docs/measurements.md](docs/measurements.md) | what was measured, and the decisions it led to |
| [docs/oepl1-bridge.md](docs/oepl1-bridge.md) | the OEPL1 bridge in the AP |

The protocol it speaks (tag <-> AP and coordinator <-> AP) is specified in
[OEPL2_Protocol](https://github.com/OpenEPaperLink/OEPL2_Protocol/tree/main/spec).

## Bugs

Open an [issue](https://github.com/OpenEPaperLink/OEPL2_AP_Firmware/issues/new/choose). The form asks for the
coordinator's debug bundle, the AP's statistics and, if you can, its UART log.

## License

GPL-3.0-or-later with an additional permission for the vendors' radio libraries
([LICENSE](LICENSE), [LICENSE-EXCEPTION.md](LICENSE-EXCEPTION.md)): commercial use is allowed, and changes to this
firmware stay open. See [AUTHORS.md](AUTHORS.md).

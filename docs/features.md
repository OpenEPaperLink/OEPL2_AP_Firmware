# Features by platform

Features live in `core/` and so come to every platform at once. This table is where differences are written down: **add
a row with every new feature**, and change a cell when a platform gets or loses something.

✅ works, tested on hardware · 🔨 built in, not yet tested on this chip · ❌ not available

A 030D build, the first with the code in `core/`, ran on a C6 and an H2 in a live network: updates over the link,
check-ins, images, measuring channels and answering OEPL1 tags. The ESP32's other ✅ are from 030C and were not
repeated. Neither was power-cycled with 030D yet.

The EFR32 columns are **experimental** ([what that means](../platforms/efr32/README.md#experimental)).

| | ESP32-C6 | ESP32-H2 | EFR32MG24 | EFR32MG21 |
|---|---|---|---|---|
| Boards | any with native USB | any with native USB | Seeed XIAO MG24 | Sonoff ZB-GW03 |
| **Tags** | | | | |
| Check-ins, commands, keys on demand | ✅ | ✅ | 🔨 | ✅ check-ins and unpair; keys on demand not tested |
| Discovery, pairing window, identify | ✅ | ✅ | 🔨 | ✅ |
| Images and tag firmware, sealed or MAC per block | ✅ | ✅ | 🔨 | ✅ images with a MAC per block; the rest not tested |
| Roaming (hears tags of other APs) | ✅ | ✅ | 🔨 | ✅ tags moved to it and away from it |
| OEPL1 bridge: listen, answer, migrate | ✅ | ✅ | 🔨 | ✅ migrated an 11.6" M3 tag; slower: one block buffer |
| **Radio** | | | | |
| Channel set by the coordinator | ✅ | ✅ | 🔨 | ✅ |
| Transmit power set by the coordinator | ✅ | ✅ | 🔨 | 🔨 -20 to 20 dBm accepted, output not measured |
| Radio off (`RF_ENABLE`) | ✅ | ✅ | 🔨 | 🔨 |
| Measuring channels: energy, other 802.15.4 traffic (`SCAN`) | ✅ | ✅ | 🔨 | ✅ |
| **Link** | | | | |
| USB | ✅ | ✅ | 🔨 through the board's USB-serial chip | ❌ no USB |
| UART, or TCP through a bridge | ✅ build option | ✅ build option | 🔨 always | ✅ always |
| Set up over USB (`CONFIG_SET`) | ✅ | ✅ | 🔨 | ❌ no USB |
| Claiming (set up over any link) | 🔨 | 🔨 | 🔨 | ✅ |
| **Maintenance** | | | | |
| Update over the link, with trial and rollback | ✅ | ✅ | 🔨 | ✅ |
| Statistics, pacing test, log lines | ✅ | ✅ | 🔨 | ✅ statistics; the rest not tested |
| Watchdog restarts a hung AP | ❌ | ❌ | 🔨 | 🔨 |
| Log on a second UART | ✅ | ✅ | ❌ | ❌ |
| First install | USB | USB | 🔨 USB (SWD) | ✅ SWD, once |

## Limits

| | ESP32-C6 | ESP32-H2 | EFR32MG24 | EFR32MG21 |
|---|---|---|---|---|
| Tags in the table (others get their key on demand) | 2048, 1286 with the free memory measured | 1024, 416 with the free memory measured | 1024 | 32 on the ZB-GW03 |
| Image cache | 96 KB | 48 KB | 96 KB | 8 KB on the ZB-GW03 |
| Room for the application | 1.9 MB | 1.9 MB | 448 KB | 240 KB |

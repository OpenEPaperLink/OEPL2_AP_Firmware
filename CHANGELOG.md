# Changelog

The AP firmware's versions (`AP_FW_VERSION` in `core/ap.h`). Each release's notes are its section here.

## 030D (not released yet)

- The access point is now in `core/`, shared by every platform; the ESP32 parts are behind `core/hal.h`.
- Claiming: a new AP without a link key can be set up over a UART or TCP link too, in the first 10 minutes after
  power-on (needs a coordinator that supports it).
- EFR32MG24 and EFR32MG21 (in development).
- Measuring channels (`SCAN`): how much energy there is on each channel, and how much 802.15.4 traffic of others, so
  the coordinator can choose a quiet one.
- Over a slow link (UART), the AP asked for image chunks again while they were still on their way; the copies filled the
  link and a tag could give up on the image. It now waits as long as chunks keep arriving.
- ZB-GW03: the UART and the bootloader run at 460800 baud; the gateway's ESPHome configuration has to match.

## 030C

- Read-ahead after a block burst again: 030B's read-ahead before the burst made the AP ask twice for chunks still in
  its receive buffer, and the H2 dropped link data.

## 030B

- Read-ahead before a block burst instead of after it (reverted in 030C).

## 030A

- USB receive buffer 16 KB (C6) / 8 KB (H2): the driver dropped link data while a burst held the engine lock, and
  blocks stalled for about 245 ms.
- Dropped link frames are counted (`link_bad` in the statistics).
- A chunk asked for but not arrived is asked for again after 100 ms (was 200 ms).
- Read-ahead fetches at least a whole block.

## 0309 and earlier (December 2026)

The first OEPL2 AP: check-ins answered from pushed keys, discovery and pairing (pairing window at the AP), image and
firmware transfers from a chunk cache with per-block fetching and BLOCK_WAIT, keys on demand, firmware updates over
the link with rollback, TX power, the OEPL1 bridge (listen, answer, migrate), the single compact CHECKIN format.

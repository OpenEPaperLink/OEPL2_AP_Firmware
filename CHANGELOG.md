# Changelog

The AP firmware's versions (`AP_FW_VERSION` in `platforms/esp32/main/ap.h`). Each release's notes are its section here.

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

# Architecture

The AP firmware is small (about 2400 lines of C) and does one thing: answer tags fast, from what the coordinator gave
it. The protocol is in [OEPL2_Protocol/spec](https://github.com/OpenEPaperLink/OEPL2_Protocol/tree/main/spec); this page
is about how this implementation does it.

## Files (platforms/esp32/main)

| file | what |
|---|---|
| `main.c` | start-up: NVS, the OTA trial check, then the engine and the link |
| `engine.c` | the protocol engine: radio frames, tag table, chunk cache, check-ins, block bursts, identify, pairing |
| `link.c` | the coordinator link: SLIP framing, the PSK handshake, sealed records, USB and UART transports, provisioning |
| `crypto.c` | AES-CCM, CBC-MAC, key derivation (mbedTLS AES) |
| `apota.c` | firmware updates over the link: two app slots, trial boot, rollback |
| `oepl1.c` | the OEPL1 bridge, kept apart behind three hooks ([oepl1-bridge.md](oepl1-bridge.md)) |
| `ap.h` | shared definitions, the version and the firmware marker |

## Tasks

| task | priority | does |
|---|---|---|
| `engine` | 12 | takes received 802.15.4 frames from a queue and handles each under the engine lock |
| `oepl1` | 11 | OEPL1 block bursts (when the bridge is built in) |
| `usb` (and `uart`) | 9 | reads the link, reassembles SLIP frames, verifies records, hands messages to the engine |
| `otatrial` | 5 | after an update: restarts into the previous image unless a coordinator session comes up in 120 s |

**One lock.** The engine state (tags, images, chunks) is protected by one mutex. The engine task holds it while it
handles a frame, including a whole block burst (up to about 200 ms for a 4 KB block). The link task takes it for every
message from the coordinator. So the USB driver's receive buffer must hold what arrives meanwhile: 16 KB on the C6,
8 KB on the H2. The driver drops what doesn't fit, and those dropped frames are counted as `link_bad` in the statistics.
(Storing chunks during a burst would need the cache under its own lock: a possible improvement.)

## Memory

Sized at boot from the free heap, keeping 96 KB for the radio, the link and crypto:

| | C6 | H2 |
|---|---|---|
| chunk cache (1 KB chunks) | up to 96 | up to 48 |
| tag table | up to 2048 tags | up to 1024 tags |

The tag table gets 3/4 of what is left after the cache. A table entry holds the tag's MAC, Ka, its last counter, its
pending command (up to 24 bytes), and transfer state.

## Check-ins

1. A CHECKIN arrives; the AP checks the counter (above the last one) and the MIC under the tag's Ka.
2. It answers within a few ms: a sealed REPLY if a command is pending or the interval changed, otherwise the 8-byte ACK
   token.
3. It forwards the check-in body (up to 64 bytes) to the coordinator, with its own RSSI/LQI reading.

## Images

- **The cache:** images are known by descriptor (id, size, type, flags); their data lives in 1 KB chunks, least
  recently used out.
- **A BLOCK_REQ** whose chunks are cached is served at once. After the burst the AP asks the coordinator for the next
  block (read-ahead: at least 2 chunks, a whole block for larger blocks), so the tag's next request finds it.
- **A BLOCK_REQ for missing chunks** is deferred: the AP asks for them (EV_BLOCK_NEED), answers BLOCK_WAIT (120 ms),
  and sends the burst when they arrive (within 1.5 s). A chunk asked for but not arrived is asked for again after
  100 ms.
- **Pacing:** the AP paces a burst with its own timer: the tag's requested gap, 0.8 ms after an ACKed frame, and up to
  3 retries with 0.3–0.7 ms of backoff on CCA or no-ACK failures.

## Keys on demand

A tag the AP has no key for is not answered; the AP asks the coordinator for its key (at most once a second per tag).
When the table is full, the tag quiet longest (preferring one with nothing pending) is dropped and reported.

## Without a coordinator

The AP answers tags only while it has a coordinator session and heard from it in the last 30 s. A lone AP stays silent,
so its tags move on to an AP that is managed.

## Updates

Two 1.9 MB app slots (`partitions.csv`). The coordinator sends the image in 1 KB records; the AP checks the chip id, the
`OEPL2-AP/<chip>/<link>/<version>` marker, the link type (over a UART link it must match, or the AP would be lost behind
its bridge), and the image's own checksum and SHA-256, then boots it on trial. NVS stays at 0x9000, so a USB reflash
keeps the link key unless the full image is written.

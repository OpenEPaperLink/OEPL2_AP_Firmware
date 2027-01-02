# Changelog

The AP firmware's versions (`AP_FW_VERSION` in `core/ap.h`). Each release's notes are its section here.

## 0313

- **Two more OEPL1 access points can move to OEPL2:** the [Mini AP v4](https://github.com/nlimper/Mini-AP-v4)
  (OEPL1 `OpenEPaperLink_Mini_AP_v4`) and the C6 Nano AP (`ESP32_S3_C6_NANO_AP`), besides the yellow AP. The S3
  firmware (`oepl2-bridge-s3-<board>-0004.bin`, boards `yellow`, `mini-v4`, `c6-nano`) has their pins and screens: a
  160x80 layout for the Mini AP v4; none on the Nano, whose LED blinks the state instead (see
  `platforms/s3bridge/README.md`). Their C6 runs the same `c6u` build. Tested on hardware: the yellow AP and the C6
  Nano AP (moved from OEPL1 by a coordinator); the Mini AP v4 is built, not yet tried on a board.
- The radio firmware itself is unchanged since 0312 (only its version).

## 0312

- **Release** (OEPL2_Protocol spec/12, RELEASE 36 / EV_RELEASED B5): the coordinator that holds an AP's link key can
  let the AP go. The AP erases its key and name, checks that they are gone, confirms, and restarts claimable: another
  coordinator can claim it in the next 10 minutes, over USB or the network. Moving an AP between coordinators no
  longer needs a USB link or a reflash (the ZB-GW03 had no other way). Coordinator 2.10.0 or later offers it when an
  AP is removed.
- ESP32: settings without a key now erase the stored one (it stayed in NVS and came back at the next start).

## 0311

- **Fixed: tags losing their key on an AP with a small tag table** (EFR32MG21: 16). When the table was full, the AP
  dropped the tag it had heard from least recently, and a tag that only passed by (a scan from a tag that lives on
  another AP gets its key on demand) counted as recent. So every scan could push out a tag that lives on this AP,
  which then needed its key again at its next check-in: with enough tags a tag could lose its key between every two
  check-ins, and one never finished a firmware update. Now a tag that checked in, asked for a block or sent its
  identify here within three of its intervals is evicted only when the table holds nothing else; visitors push
  out each other first.

## 0310

- **The JOIN_REQ reaches the coordinator with up to 32 bytes** (was 16): room for the model code from the tag's label
  (JOIN_REQ flag MODEL, OEPL2_Protocol spec/14), so a coordinator can name a tag before it pairs.
- Fixed (code review): on a board with two link ports, frames from both were decrypted into one shared buffer at
  once; they're now handled one at a time.
- Fixed: the OEPL1 burst read its block without the engine lock, so a withdrawn offer could free it mid-burst (MG21).
- Fixed: a JOIN_ACCEPT of 126-127 bytes was taken but can't be sent (125 at most): refused with a log line; the ESP32
  radio refuses frames over 125 bytes (one of 127 overran its buffer).
- The MG21 asks for at most 5 chunks at once (its link's receive ring holds 6 KB); an ESP32 with the UART link gets
  as much receive room as over USB.
- Authentication-failure reports are limited to 20 a second in all: forged frames can't flood the link.
- The EFR32 build tools check the Simplicity SDK's sha256 too.

## 030F

- **EFR32: ACKs from 88MZ100 tags are heard:** the radio is back in receive 100 µs after sending (was 182 µs). An
  MG21 missed most ACKs from 88MZ100 tags, sent every image part three times, and 88MZ100 firmware up to 0113 never
  finished a transfer through it ([platforms/efr32/README.md](platforms/efr32/README.md#radio-timing-acks)).
- **EFR32 files in the release:** CI builds the EFR32 boards too (`platforms/efr32/tools.sh` fetches the Silicon Labs
  tools), and attaches their update `.bin`, `-full.gbl` and `-factory.hex`; the manifest lists them.
- EFR32: `ACK_DIAG` build option: counts image parts without an ACK and the ACK frames heard, for the coordinator log.

## 030E

030D was never released: 030E has everything below.

- **Memory:** nothing allocates memory while the AP runs any more (but the channel measurement's task). The identify
  packet and the JOIN_ACCEPT frames come from small pools taken at boot; before, a failed allocation on a fragmented
  heap made the AP answer nothing: a tag sent its identify at every check-in for ever, or could not pair.
- **Identify loop fixed:** a part the tag sends again just after its identify completed gets an acknowledgement for
  every part, instead of starting a new, incomplete set.
- **OEPL1 migrations through an EFR32MG21** work: the bridge's 4 KB block buffer is four 1 KB pieces, taken when a
  migration starts and given back after it (a single 4 KB piece was often not to be had).
- **EFR32MG21 updates:** new firmware gets the whole memory reserve while it is on trial (it could not reach the
  coordinator and rolled back); 300 s trial on the EFR32, whose link may run through a TCP gateway.
- The channel measurement borrows image-cache buffers when the heap is too small for its task.

- The access point is now in `core/`, shared by every platform; the ESP32 parts are behind `core/hal.h`.
- Claiming: a new AP without a link key can be set up over a UART or TCP link too, in the first 10 minutes after
  power-on (needs a coordinator that supports it).
- EFR32MG21 (ZB-GW03) and EFR32MG24 (XIAO MG24): release files for the ZB-GW03 and the XIAO MG24 boards.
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

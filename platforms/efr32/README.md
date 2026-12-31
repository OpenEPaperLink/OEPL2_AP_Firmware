# The access point on Silicon Labs EFR32

For the EFR32MG21 and EFR32MG24. See [docs/features.md](../../docs/features.md) for what was tested on hardware.

## Experimental

**The EFR32 access points are experimental.** For a network you rely on, use an ESP32-C6 or H2. What to expect:

- **EFR32MG21 (ZB-GW03): small networks only.** 64 KB of RAM leaves room for about 16 tags in the AP's table, 13
  keys and an 8 KB image cache. More tags work, but their keys come on demand, which can cost a tag its first try.
- **A slow link:** the ZB-GW03 talks to the coordinator over a UART at 460800 baud, through the gateway's ESP32 and
  TCP. Every image chunk the AP doesn't have costs a round trip, so transfers are slower than over USB, and while one
  tag's transfer runs, other tags' check-ins and scans can go unanswered (a tag may then pick a weaker AP for a while;
  the coordinator moves it back).
- **Fewer hours of testing** than the ESP32s, and the MG24 less than the MG21. Fixes found on the EFR32 so far: the
  heap during an update's trial boot (030E), and the ACK timing (030F, [below](#radio-timing-acks)).
- **Updates:** check that each AP update is confirmed (the coordinator logs "new firmware ... confirmed"). An image
  that doesn't fit the RAM rolls back by itself, and with the same version number that is easy to miss.

| board (`build.py` name) | chip | link |
|---|---|---|
| `xiao-mg24` | EFR32MG24B220F1536IM48 | USB-C (through the board's USB-serial chip), and a UART: D6 = TX, D7 = RX, 115200 |
| `xiao-mg24-ufl` | the same, with the U.FL connector as antenna | the same |
| `zb-gw03` | EFR32MG21A020F768IM32 in the Sonoff/eWeLink ZB-GW03 | UART 460800 to the gateway's ESP32, which makes it a TCP port |

## Building

Needs Silicon Labs' `slc-cli` (with Java 21), Simplicity SDK 2026.6 and arm-none-eabi-gcc 14.2. `tools.sh` fetches
them all (Linux x86_64, about 4 GB unpacked), pinned, from Silicon Labs' and Arm's download sites:

```sh
./tools.sh ~/silabs
T=~/silabs; export SLC=$T/slc-cli/slc SISDK=$T/sdk GCC_DIR=$T/gcc PATH=$T/java21/jre/bin:$PATH
export SLC_TOOL_PATHS=$T/python:$T/java21:$T/slc-cli
python3 build.py                # every board, or: python3 build.py zb-gw03
./release.sh                    # every board, and the release files in dist/ (what CI attaches to a release)
```

In `out/<board>/`:

| file | for |
|---|---|
| `oepl2-ap-<chip>-<link>-<version>.bin` | updating a running AP over the coordinator link |
| `oepl2-ap-<chip>-<link>-<version>-factory.hex` | the first install with a debug probe: bootloader and AP |
| `oepl2-ap-<chip>-<link>-<version>-full.gbl` | recovery over the UART, with the bootloader from the factory image |

The factory image and the GBL also clear the settings: the AP is new again, and can be claimed.

`AP_DEFINES="RADIO_TRACE=320" python3 build.py zb-gw03` adds a log of the last 320 frames in RAM (`radioTrace` in
app/radio.c), to read with a debug probe while the AP runs.

## ZB-GW03

**First install: a debug probe (SWD), once.** The bootloader the gateway comes with only accepts firmware signed by the
manufacturer, so it has to be replaced. Connect to the EFR32 module: SWCLK = PA01, SWDIO = PA02, GND, and the probe's
VTref to 3.3 V, with the gateway powered as usual.

The chip may be locked (the one tested was): it then has to be erased as a whole first, which opens it after switching
the gateway off and on. Its firmware can't be read or saved before that. Then write the factory image, which replaces
the bootloader and the Zigbee coordinator firmware for good.

**ESPHome** on the gateway's ESP32 makes the UART a TCP port, with
[stream_server](https://github.com/oxan/esphome-stream-server). The AP and its bootloader use 460800 baud, not the
115200 that most ZB-GW03 configurations have. ESPHome also restarts itself when no API client connects for 15 minutes,
which cuts the AP off for a while; without Home Assistant, turn that off. Change this in the gateway's configuration:

```yaml
api:
  reboot_timeout: 0s

uart:
  id: uart_zigbee
  rx_pin: GPIO4
  tx_pin: GPIO2
  baud_rate: 460800
  rx_buffer_size: 4096

stream_server:
  uart_id: uart_zigbee
  port: 6638
  buffer_size: 4096
```

**From 115200 to 460800:** the AP can't be reached while the two sides differ. Update ESPHome first, then write the new
factory image with a debug probe (this clears the settings). An older bootloader stays at 115200: updates over the link
don't replace it.

**Large bursts restart the gateway.** Its TCP server passes on everything it received before ESPHome gets a turn, and
at 115200 baud 64 KB took longer than the ESP32's watchdog allows (40 KB went well). At 460800 the same burst takes a
quarter of the time; its limit wasn't measured. The coordinator doesn't send that much at once; own tools should wait
for an answer every few KB. The link carries at most 46 KB/s.

**Channel 20 is not usable on the gateway tested:** it has a constant signal of about -70 dBm there, probably the 49th
harmonic of its 50 MHz Ethernet clock (2450 MHz), so the AP never finds the channel free. Measure the channels first.

**Setting it up:** restart the gateway, and within 10 minutes add an access point in the coordinator with
`<address>:<port>`. The AP has no USB, so it gets its link key by claiming.

**Recovery over the network:** hold download mode (PA00 low) while resetting the EFR32, both available as switches in
ESPHome. The bootloader then takes the `-full.gbl` with XMODEM, on the same TCP port. Normal updates don't need this.
Nothing else may connect to the port meanwhile: the gateway passes on what every client sends, and the bootloader stops
the upload at an unexpected byte. So pause this AP's link in the coordinator first
(`PATCH /api/aps/{mac}` with `{"paused": true}`), or stop the coordinator if it doesn't have that yet: it keeps trying to
reconnect. Turning the AP's radio off isn't enough, because the link stays open. An upload that was stopped
can simply be started again.

## Flash layout

[layout.h](layout.h) has the numbers. Everything but EXEC, NEW and OLD stays as it is during updates.

| | what | MG21 | MG24 |
|---|---|---|---|
| bootloader | Gecko bootloader, XMODEM over the UART | 16 KB | 24 KB |
| stage2 | installs updates, rolls back ([stage2/](stage2/)) | 8 KB | 8 KB |
| EXEC | the application that runs | 240 KB | 448 KB |
| NEW | an update as received | 240 KB | 448 KB |
| OLD | the application before the update | 240 KB | 448 KB |
| state, settings | how far an update is; name and link key, two copies | 3 × 8 KB | 3 × 8 KB |

## Updates

1. The coordinator sends the `.bin` over the link; the AP writes it to NEW while it keeps working, and checks the chip,
   the marker, the link description and the SHA-256.
2. After a restart, stage2 checks NEW again, copies EXEC to OLD and NEW to EXEC, and starts the new application on trial,
   with a watchdog.
3. A coordinator session within 120 s confirms it. Any restart before that (a crash, a hang, no session) makes stage2 put
   OLD back.

Power may fail at any moment: every step is recorded after it is done, and repeated if it was not.
`tests/test_update.py` cuts the power during every flash operation. If no application can be started at all, stage2
enters the bootloader, for recovery over the UART.

The update image: 64 bytes of header (`ImgHeader` in layout.h: `OEPL2EFR`, header size, chip, load address, size,
SHA-256), then the application.

## Radio timing: ACKs

After sending a frame, the EFR32 needs a moment to switch its radio back to receiving: RAIL's `tx_to_rx`, set to
100 µs here (`AP_TX_TO_RX_US` in `app/radio.c`). An ACK that starts before the radio is receiving again is lost. This
is what tags have to allow for:

- **ACK timing:** 802.15.4 sends an ACK 192 µs (12 symbols) after the frame it acknowledges. An ACK that starts
  earlier than 100 µs after the AP's frame is not heard.
- **Found on the MG21:** with 182 µs (030E and earlier), it missed about 4 out of 5 ACKs from 88MZ100 tags, whose
  radio starts its ACK earlier than 192 µs. ZBS243 and nRF52811 tags were not affected. With 100 µs it catches about
  3 out of 4, which is about what the link loses anyway.
- **What it cost:** a missed ACK makes the AP send the image part again (up to three times). 88MZ100 firmware up to
  0113 asks for ACKs when it reads its signal as weak, and its AES engine stalls while its radio answers the repeats,
  so its transfers through an MG21 never finished. 88MZ100 0114 asks for no ACKs on image parts and retries a stalled
  AES run.
- **For tag firmware:** don't depend on ACKs for image parts. A tag that misses a part can ask for it again, which on
  a good link is also faster (measured on the C6: 61440 bytes in 3.9 s without ACKs, 4.3 s with).

The ESP32-C6 and H2 switch faster and caught the 88MZ100's ACKs at both settings; nothing changes for them.

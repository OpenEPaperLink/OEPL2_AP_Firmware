# OEPL2 on an ESP32-S3 + ESP32-C6 access point

The OEPL1 access points with an ESP32-S3 and an ESP32-C6 radio can become OEPL2 access points. The C6 runs the
OEPL2 AP firmware (`platforms/esp32`, build `c6u`); this folder is the firmware for the **S3**. The first board is
the "yellow" AP (OEPL1 build `ESP32_S3_16_8_YELLOW_AP`: 16 MB flash, 8 MB PSRAM, a 320x172 LCD).

What the S3 does:
- **WiFi.** It uses the network the OEPL1 firmware had saved (the same NVS keys), so after the move it is back on
  the network at once. Without a network, or when the network can't be reached for a while, it opens an open
  setup hotspot `OEPL2-AP-xxxx`: join it, and the setup page opens (or browse to `http://192.168.4.1`). Holding
  the BOOT button for 3 s opens the hotspot too.
- **The coordinator link.** TCP port **6638** is passed through to the C6's link UART (UART1, 921600 baud), byte
  for byte, as a ZB-GW03's bridge does. The link is sealed between the coordinator and the C6, so the S3 can't
  read or change it. The coordinator adds the AP as `socket://<ip>:6638` and claims the C6 over it.
- **The C6's first OEPL2 firmware.** The S3 carries a C6 image and writes it through the C6's ROM bootloader on the
  first start after the move from OEPL1. It checks first: a C6 that already runs OEPL2 is left alone. After that,
  the coordinator updates the C6 over the link (`c6u` images only: the link name must match).
- **Its screen.** The LCD shows the AP as the coordinator sees it (name, channel, tags) and what the S3 knows
  itself (WiFi, address, the radio). The coordinator's part comes over the plain-text side channel on TCP port
  **6639** ([docs/side-channel.md](../../docs/side-channel.md)).
- **A web page** (port 80), in the coordinator's style: status, WiFi, the radio's console, writing the radio again,
  and updates of this firmware.

## Moving an OEPL1 AP to OEPL2

In the coordinator: **Access points, Add access point, By IP**, then the OEPL1 AP's address. The coordinator:
1. serves this firmware under a one-time URL, and the OEPL1 firmware downloads and installs it (its own update
   from a URL, `POST /update_ota`);
2. restarts the AP and waits for this firmware to answer (`/sysinfo` has `"oepl2"`);
3. waits while the S3 writes OEPL2 to the C6 (about half a minute; the LCD shows the progress);
4. claims the C6 over `socket://<ip>:6638`, within the 10 minutes after the C6 started.

The coordinator needs this firmware in its AP firmware library: from a release (`oepl2-bridge-s3-<board>-<ver>.bin`),
or uploaded there.

**Going back** needs the OEPL1 firmware flashed by hand: over USB, or as an OEPL1 `.bin` on this firmware's web
page (**This firmware, Install**). The OEPL1 data partition (LittleFS) is left as it was.

**If the new firmware doesn't start properly**, it goes back to OEPL1 by itself: three crashes in a row before it
has run for 30 s switch the boot partition back to the other app (the OEPL1 firmware it was installed from; a power
cut doesn't count). The OEPL1 bootloader doesn't do this on its own: OEPL1's update marks the new image as valid at
once.

**Updates of this firmware** come from the coordinator: the AP's card offers a newer S3 firmware from the library
("Update S3 to ..."); the coordinator uploads it (as **This firmware, Install** on the web page does). A restart of
the S3 leaves the C6 running, so the radio's session goes on.

## Pins (yellow AP)

| | S3 pin | C6 pin |
|---|---|---|
| link UART (S3 UART1, 921600 baud) | TX 17, RX 18 | RX GPIO2, TX GPIO3 (C6 UART1) |
| ROM and console UART (S3 UART2, 115200) | RX 19, TX 20 | TX GPIO16, RX GPIO17 (C6 UART0) |
| C6 reset (EN) | 47 | |
| C6 boot strap (GPIO9) | 21 | |
| LCD (ST7789, 172x320) | MOSI 13, SCLK 12, CS 10, DC 11, RST 1, backlight 14 | |
| RGB LED | 48 | |
| panel orientation sense | 8 | |

## Building

```
../esp32/build.sh c6u          # the C6 image this firmware carries (ESP-IDF 6.1)
pio run -e yellow              # PlatformIO, espressif32 6.11.0 (Arduino 2.0.17, as the OEPL1 firmware)
```

The platform, board settings and partition table (`large_spiffs_16MB.csv`) are the OEPL1 firmware's, so that the
OEPL1 update can install this firmware and the OEPL1 bootloader boots it. The result is
`.pio/build/yellow/firmware.bin`; it carries the marker `OEPL2-BRIDGE/s3/<board>/<version>`, which the
coordinator's firmware library uses to recognise it.

`lib/esp-serial-flasher` is Espressif's esp-serial-flasher 1.11.0 (Apache-2.0, its own `LICENSE`), as the OEPL1
firmware uses it.

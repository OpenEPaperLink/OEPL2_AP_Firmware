# Building and flashing

This page is about the ESP32-C6 and H2. The EFR32: [platforms/efr32/README.md](../platforms/efr32/README.md).

## Requirements

- **ESP-IDF 6.1** ([installation](https://docs.espressif.com/projects/esp-idf/en/latest/esp32c6/get-started/index.html)).
- An ESP32-C6 or ESP32-H2 board with a native USB port.

## Building

```sh
. $IDF_PATH/export.sh
cd platforms/esp32
./build.sh          # both chips; or ./build.sh c6 / ./build.sh h2
```

The build directories are `build-c6` and `build-h2`, with the configurations `sdkconfig.c6` and `sdkconfig.h2`. By
hand: `idf.py -B build-c6 -D SDKCONFIG=sdkconfig.c6 build`.

`./release.sh` builds both and writes the release files and `manifest.json` to `dist/` ([releases.md](releases.md)).

## Flashing

- **From the coordinator** (easiest): *Access points → Add access point → Flash a device*. Upload your
  `dist/oepl2-ap-<chip>-usb-<version>-full.bin` to the firmware library first (*Access points → Firmware library*), or
  point the coordinator's firmware sources at your releases.
- **With esptool:** `esptool.py --chip esp32c6 write_flash 0x0 dist/oepl2-ap-c6-usb-030c-full.bin`.
- **With idf.py:** stop the coordinator first (it holds the USB port), then
  `idf.py -B build-c6 -D SDKCONFIG=sdkconfig.c6 -p <port> flash`.

Writing the full image erases NVS: the AP gets a new link key when the coordinator sets it up again. `idf.py flash`
keeps NVS, so the AP keeps its key.

**Updating a running AP** goes over its link from the coordinator (*Access points → Firmware…*), with rollback; no USB
needed.

## The AP's own log

The USB port is the coordinator link, so the AP logs on UART0 (115200 baud): on most development boards that is the
second USB connector (the one with a USB-serial chip). The coordinator also shows the AP's EV_LOG lines.

## Configuration

`idf.py -B build-c6 -D SDKCONFIG=sdkconfig.c6 menuconfig`, menu *OEPL2 access point*:

| option | default | |
|---|---|---|
| `OEPL2_LINK_UART` | off | a coordinator link on a hardware UART as well (for a TCP-to-UART bridge); pins and baud rate below it |
| `OEPL2_OEPL1` | on | the OEPL1 bridge ([oepl1-bridge.md](oepl1-bridge.md)) |

Every build keeps the USB link, so an AP can always be recovered over USB.

## Tests

`tests/run.sh` runs the core as a Linux process and drives it with the coordinator's own code and simulated tags, checks
the cryptography, and cuts the power during every flash operation of an EFR32 update. It needs gcc, Python with
`cryptography` and `pyserial`, and a checkout of OEPL2_Coordinator (`OEPL2_COORDINATOR=<path>`, default: next to this
repository).

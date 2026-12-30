# The core and the platforms

`core/` is the access point: everything a tag or a coordinator can notice. A platform provides the hardware, and decides
nothing about the protocol. That keeps all APs equal: a feature or a fix in `core/` is in every build.

The contract is [core/hal.h](../core/hal.h), with the details per function. In short, a platform has:

| | |
|---|---|
| `hal_port.h` | found on the include path; the FreeRTOS headers, logging, AES for one block, the build's identity (`AP_CHIP`, `AP_LINK_DESC`) and its limits |
| system | a microsecond clock, a busy wait, strong random numbers, restart |
| settings | load and save name and link key; they must survive a restart and an update over the link |
| radio | send a frame and wait for its ACK, receive everything on a channel, transmit power |
| link ports | one or more byte streams to the coordinator, each marked as USB or not |
| updates | store an image, verify it, boot it on trial, go back |

and calls `apStart()` when its system runs.

## Rules

- **The core uses FreeRTOS directly** (tasks, queues, mutexes; 1000 Hz tick). Both vendor SDKs have it.
- **Radio:** receive every frame with a good FCS (promiscuous), don't send automatic ACKs, but do wait for one after
  sending a frame that asks for it. `engineRxIsr()` is called from the interrupt, with the time of reception.
- **Link writes** may block for a short time, not for long: the engine writes while it holds its lock.
- **Link receive buffers** must hold what arrives while the engine is busy with a burst (up to 200 ms).
- **`AP_LINK_DESC`** describes how this build reaches its coordinator, for example `uart0-b1-b0-460800-gw03` (lower case
  letters, digits, dashes). An update that arrives over a UART must have the same description, or the AP could never be
  reached again. Put everything in it that must not change by accident: pins, baud rate, antenna.
- **Settings and the update slot** must survive losing power at any moment.
- **`usb`** in a link port means: whoever is on it has the device in their hands. Only such a port accepts a link key
  without a claim.

## A new platform

1. Copy the shape of `platforms/esp32/` or `platforms/efr32/`. `tests/host/` is the smallest example.
2. Pick an `AP_CHIP` number and name; the coordinator needs to know them too (OEPL2_Protocol spec/12).
3. Run `tests/run.sh`; add tests for code of the platform that can run on a PC, above all its update code.
4. Add a column to [features.md](features.md) and a build to `.github/workflows/build.yml`.

## A new EFR32 board

Add a header in `platforms/efr32/boards/` and a line to `BOARDS` in `platforms/efr32/build.py`: pins, chip, crystal
tuning, bootloader pins. A new chip also needs its numbers in `layout.h`.

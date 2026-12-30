// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#pragma once
// Everything the core needs from a platform (docs/porting.md). The core runs on FreeRTOS on every platform; the rest
// of the hardware is behind these functions and the platform's own hal_port.h, which provides:
//   - the FreeRTOS headers, with a 1000 Hz tick
//   - HAL_ISR           attribute for core functions called from an interrupt (IRAM on the ESP32)
//   - HAL_STACK(bytes)  xTaskCreate's stack size argument (bytes on the ESP32, words elsewhere)
//   - HAL_LOGI/W/E(tag, fmt, ...)
//   - HalAes and halAesInit / halAesEnc / halAesFree: AES-128 encryption of one block (core/aes.h: in software)
//   - AP_CHIP, AP_CHIP_NAME, AP_LINK_DESC: the build's identity (CONFIG_INFO, AP_READY, the firmware marker)
//   - AP_MAX_TAGS, AP_MAX_CHUNKS, AP_HEAP_RESERVE: limits for the tables, sized from free memory at boot
//   - AP_NEED_REPEAT_MS (optional): for a slow link, see engine.c
//   - AP_RX_QUEUE: received frames waiting for the engine task
//   - AP_LINK_PORTS: how many coordinator link ports the build has
//   - AP_OEPL1: 1 = with the OEPL1 bridge. AP_OEPL1_BLOCKS: its 4 KB buffers, 2 (default) or 1 (slower)
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hal_port.h"

// ---- time, randomness, system
int64_t halUs(void);            // since boot
void halDelayUs(uint32_t us);   // busy wait, for less than a tick
uint32_t halRandom(void);       // for jitter and backoff
void halRandomBytes(void *p, size_t n);  // for keys and nonces: must be cryptographically strong
size_t halFreeHeap(void);
void halRestart(void);

// ---- settings that survive a restart and an update over the link
typedef struct {
    char name[33];
    bool hasPsk;
    uint8_t psk[16];
} ApCfg;
void halCfgLoad(ApCfg *c);
bool halCfgSave(const ApCfg *c);

// ---- radio: 802.15.4 on 2.4 GHz, hearing every frame (promiscuous, no automatic ACKs)
enum { HAL_TX_OK = 0, HAL_TX_NO_ACK = 1, HAL_TX_FAIL = 2, HAL_TX_REFUSED = 3 };
void halRadioInit(uint8_t mac[8], uint8_t channel);  // up and receiving; mac = our address, over-the-air byte order
void halRadioChannel(uint8_t channel);               // and receive there
int8_t halRadioTxPower(int8_t dbm);                  // clamped to what the radio can do; returns what it applied
int8_t halRadioTxPowerGet(void);
// Send one MAC frame (len without FCS) and wait for the result, including the ACK if the frame asks for one.
// REFUSED: the radio could not start at all. halRadioReceive() follows after the last attempt.
int halRadioTx(const uint8_t *f, size_t len, bool cca);
void halRadioReceive(void);
int8_t halRadioEnergy(void);  // energy on the channel now, over about 0.1 ms, in dBm; -128: not possible now
// The platform calls this from its receive interrupt, for every frame with a good FCS (len without FCS). True: a
// higher priority task was woken, yield at the end of the interrupt.
bool engineRxIsr(const uint8_t *f, size_t len, int8_t rssi, uint8_t lqi, int64_t us);

// ---- coordinator link ports. The platform's reader tasks pass what they receive to linkRx() (link.h part of ap.h)
typedef struct {
    const char *name;
    bool usb;  // a USB port of the AP itself: whoever is on it has the AP in hands (CONFIG_SET is accepted)
    void (*write)(const uint8_t *p, size_t n);  // may block shortly, may drop when the host doesn't read
} HalLinkPort;
extern const HalLinkPort halLinkPorts[AP_LINK_PORTS];
void halLinkInit(void);
void halLinkStart(void);  // start the reader tasks

// ---- firmware update storage. Functions that can fail return 0 or an E_OTA status (2 refused, 3 wrong image) and
// put the reason in msg
bool halOtaOnTrial(void);  // this boot runs a new image that is not confirmed yet
void halOtaConfirm(void);  // keep it. Without this, the next restart goes back to the previous image
int halOtaBegin(uint32_t size, char *msg, size_t mn);
int halOtaCheckHead(const uint8_t *d, size_t n, char *msg, size_t mn);  // the image's first bytes: format and chip
bool halOtaWrite(uint32_t off, const uint8_t *d, size_t n);             // in order, without gaps
bool halOtaRead(uint32_t off, uint8_t *d, size_t n);
int halOtaEnd(char *msg, size_t mn);  // verify the whole image and boot it next time; success: msg = where it is
void halOtaAbort(void);

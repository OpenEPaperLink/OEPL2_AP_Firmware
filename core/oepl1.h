// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#pragma once
// OEPL1 bridge (oepl1.c): hear OEPL1 tags and, when the coordinator asks, move them to OEPL2 by an OEPL1 firmware
// update. Self-contained on purpose: drop oepl1.c (or set AP_OEPL1 to 0) and these become no-ops.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hal.h"

#define OEPL1_PAN 0x4447

#if AP_OEPL1
void oepl1Init(void);
// at boot, before the engine sizes its tables from the free heap: the block buffers (AP_OEPL1_BLOCKS x 4 KB)
void oepl1Reserve(void);
// a frame on PAN 0x4447, from the engine task with the engine lock held: replies must go out within milliseconds
void oepl1Frame(const uint8_t *f, size_t len, int8_t rssi, uint8_t lqi, int64_t rxUs);
// M_OEPL1_* from the coordinator (engine lock held); true if it was one
bool oepl1Handle(const uint8_t *m, size_t n);
#else
static inline void oepl1Init(void) {}
static inline void oepl1Reserve(void) {}
static inline void oepl1Frame(const uint8_t *f, size_t len, int8_t rssi, uint8_t lqi, int64_t rxUs) {}
static inline bool oepl1Handle(const uint8_t *m, size_t n) { return false; }
#endif

// from the engine, for oepl1.c
int engineTxLocked(const uint8_t *f, size_t len);  // caller holds the engine lock
// caller holds the lock: send no earlier than notBeforeUs (halUs), without a channel check
int engineTxAt(const uint8_t *f, size_t len, int64_t notBeforeUs);
int engineTx(const uint8_t *f, size_t len);        // takes the engine lock

// link records (OEPL2_Protocol spec/13-oepl1-bridge.md)
enum {
    M_OEPL1_CFG = 0x31,    // mode nextCheckIn(2): 0 listen only (report what is heard), 1 answer (PONG, "no data")
    M_OEPL1_OFFER = 0x32,  // mac(8) imageId(4) size(4) dataVer(8): offer this firmware (size 0: withdraw)
    M_OEPL1_DATA = 0x33,   // imageId(4) block offset(2) data: part of a 4 KB OEPL1 block (answer to E_OEPL1_NEED)
    E_OEPL1_NEED = 0xB1,   // mac(8) imageId(4) block: send this block
    E_OEPL1_XFER = 0xB2,   // mac(8) kind block parts frames lateMs(2): kind 0 block sent, 1 transfer complete,
                           // 2 refused (busy with another tag / nothing offered)
};

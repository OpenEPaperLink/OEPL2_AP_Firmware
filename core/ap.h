// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#pragma once
// OEPL2 access point: the core, shared by every platform. The protocol: the OEPL2_Protocol repository, spec/.
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hal.h"

#define AP_FW_VERSION 0x0313
#define AP_FW_VERSION_STR "0313"  // keep in step: part of the firmware marker below
// Marker found in the image by the AP (before accepting an update) and by the coordinator (to list firmware files)
#define AP_MARKER "OEPL2-AP/" AP_CHIP_NAME "/" AP_LINK_DESC "/" AP_FW_VERSION_STR
#define OEPL2_PAN 0x4F32

// link, plain frames
enum {
    L_HELLO = 0x01, L_CONFIG_SET = 0x02, L_CONFIG_GET = 0x03, L_CLAIM = 0x04, L_SEALED = 0x10,
    L_HELLO_AP = 0x81, L_CONFIG_OK = 0x82, L_CONFIG_INFO = 0x83, L_CLAIM_OK = 0x84, L_ERROR = 0x8F,
};

// link, messages inside SEALED
enum {
    M_SESSION = 0x20, M_TAG_SET = 0x21, M_TAG_DEL = 0x22, M_CMD_SET = 0x23, M_IMG_PUT = 0x24, M_IMG_DEL = 0x25,
    M_JOIN_SET = 0x26, M_PING = 0x27, M_PACE = 0x29, M_RF_ENABLE = 0x2A, M_JOIN_OPEN = 0x2B,
    M_IMG_INFO = 0x2C,   // imageId(4) total(4) type flags: an image exists; its 1 KB chunks come on request
    M_OTA_BEGIN = 0x2D,  // size(4): AP firmware update over the link (ota.c)
    M_OTA_DATA = 0x2E,   // offset(4) data
    M_OTA_END = 0x2F,    // reboot(1)
    M_STATS = 0x30,      // -> E_STATS
    M_TX_POWER = 0x34,   // dBm (int8): the radio's TX power (fw 0308; also set by M_SESSION) -> E_TXPOWER
    M_SCAN = 0x35,       // mask(4) msPerChannel(2) slice gap(2): measure channels (fw 030D, scan.c) -> E_SCAN
    M_RELEASE = 0x36,    // "OEPL2-RELEASE": erase the link key, then restart claimable (fw 0312, link.c) -> E_RELEASED
    E_AP_READY = 0xA0, E_JOIN = 0xA1, E_CHECKIN = 0xA2, E_BLOCK = 0xA3, E_HEARD = 0xA4, E_IMG_MISSING = 0xA5,
    E_NEED_SESSION = 0xA6, E_PONG = 0xA7, E_LOG = 0xA8, E_AUTHFAIL = 0xA9, E_DISCOVER = 0xAA, E_ASSOC = 0xAB,
    E_OEPL1 = 0xAC,  // OEPL1 tag heard (listen only): mac[8] type rssi lqi channel payload...
    E_OTA = 0xAD,         // status offset(4) text: 0 ack (next offset), 1 done (rebooting), >= 2 error
    E_BLOCK_NEED = 0xAE,  // imageId(4) chunk(2) count: send these 1 KB chunks (M_IMG_PUT)
    E_TAG_EVICTED = 0xAF, // mac(8): the tag table was full, this least recently active tag was dropped
    E_STATS = 0xB0,       // counters, see engine.c
    E_TXPOWER = 0xB3,     // dBm (int8) the radio applied (after M_SESSION and M_TX_POWER)
    E_SCAN = 0xB4,        // one measured channel, see scan.c report()
    E_RELEASED = 0xB5,    // status: 0 the key is erased (the AP restarts now), 1 refused (wrong body), 2 not stored
};

extern uint8_t g_apMac[8];  // our 802.15.4 address, over-the-air byte order

void apStart(void);  // main.c of a platform calls this once its system is up: starts everything

// link.c
void linkInit(void);   // configuration, link ports
void linkStart(void);  // reader tasks
void linkRx(int port, const uint8_t *d, size_t n);  // bytes from halLinkPorts[port], from its reader task
bool linkSend(uint8_t type, const void *a, size_t alen, const void *b, size_t blen);  // to the coordinator, sealed
bool linkUp(void);
#define LINK_FRESH_S 30
bool linkFresh(void);  // linkUp() and a coordinator record within LINK_FRESH_S
void linkLog(const char *fmt, ...);
extern uint32_t linkBadFrames;  // link frames dropped (CRC or overflow) since the last M_STATS

// engine.c
void engineInit(void);                           // tables, 802.15.4 up
void engineStart(void);                          // radio task
void engineHandle(const uint8_t *m, size_t n);  // a message from the coordinator
void engineLinkDown(void);
uint32_t msNow(void);  // ms since boot, never 0
void engineLock(void);
void engineUnlock(void);
bool engineLockQuiet(uint32_t ms);  // lock once no tag is being served or was heard for ms; true: tags use this AP
uint8_t engineChannel(void);
void engineAway(bool away);  // the radio is on another channel: frames go to scanFrame() only

// scan.c: measuring channels
void scanHandle(const uint8_t *m, size_t n);
void scanStop(void);
bool scanActive(void);  // a channel measurement is running (its task exists)
// Under the engine lock: free up to n chunk-cache buffers (their data is only a cache: the coordinator sends a chunk
// again when it is asked for) so a short-lived task fits in a small heap (the scan on an EFR32MG21). Returns the
// number freed. The engine takes them back by itself once no scan runs.
int engineLendChunks(int n);
void scanFrame(const uint8_t *f, size_t len, int8_t rssi, bool known);

// ota.c: firmware update over the coordinator link, with rollback
void otaBootCheck(void);                            // at boot: is this a new image on trial?
size_t otaTrialMemory(void);                        // what the guard of a new image takes, until it ends
void otaSessionUp(void);                            // a coordinator session: the new image works, keep it
bool otaHandle(const uint8_t *m, size_t n, bool viaUsb);  // M_OTA_*; true if it was one
uint8_t otaState(void);                             // 0 normal, 1 on trial (rolls back without a coordinator)
extern const char apMarker[];

static inline uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static inline uint16_t rd16(const uint8_t *p) { return p[0] | (p[1] << 8); }
static inline void wr32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static inline void wr16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }

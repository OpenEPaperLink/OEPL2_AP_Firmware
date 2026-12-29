// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#pragma once
// OEPL2 access point (ESP32-C6). The protocol: the OEPL2_Protocol repository, spec/.
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AP_FW_VERSION 0x030C
#define AP_FW_VERSION_STR "030c"  // keep in step: part of the firmware marker below
#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ESP32C6
#define AP_CHIP 6
#define AP_CHIP_NAME "c6"
#elif CONFIG_IDF_TARGET_ESP32H2
#define AP_CHIP 2
#define AP_CHIP_NAME "h2"
#else
#define AP_CHIP 0
#define AP_CHIP_NAME "?"
#endif
// How this build reaches the coordinator. An update over the link must keep it (apota.c): an AP behind a UART
// bridge that boots firmware without that UART is lost until someone plugs in USB.
#define AP_STR_(x) #x
#define AP_STR(x) AP_STR_(x)
#if CONFIG_OEPL2_LINK_UART
#define AP_LINK_DESC "uart" AP_STR(CONFIG_OEPL2_UART_NUM) "-" AP_STR(CONFIG_OEPL2_UART_TX) "-" AP_STR(CONFIG_OEPL2_UART_RX) "-" AP_STR(CONFIG_OEPL2_UART_BAUD)
#else
#define AP_LINK_DESC "usb"
#endif
// Marker found in the image by the AP (before accepting an update) and by the coordinator (to list firmware files)
#define AP_MARKER "OEPL2-AP/" AP_CHIP_NAME "/" AP_LINK_DESC "/" AP_FW_VERSION_STR
#define OEPL2_PAN 0x4F32

// link, plain frames
enum {
    L_HELLO = 0x01, L_CONFIG_SET = 0x02, L_CONFIG_GET = 0x03, L_SEALED = 0x10,
    L_HELLO_AP = 0x81, L_CONFIG_OK = 0x82, L_CONFIG_INFO = 0x83, L_ERROR = 0x8F,
};

// link, messages inside SEALED
enum {
    M_SESSION = 0x20, M_TAG_SET = 0x21, M_TAG_DEL = 0x22, M_CMD_SET = 0x23, M_IMG_PUT = 0x24, M_IMG_DEL = 0x25,
    M_JOIN_SET = 0x26, M_PING = 0x27, M_PACE = 0x29, M_RF_ENABLE = 0x2A, M_JOIN_OPEN = 0x2B,
    M_IMG_INFO = 0x2C,   // imageId(4) total(4) type flags: an image exists; its 1 KB chunks come on request
    M_OTA_BEGIN = 0x2D,  // size(4): AP firmware update over the link (apota.c)
    M_OTA_DATA = 0x2E,   // offset(4) data
    M_OTA_END = 0x2F,    // reboot(1)
    M_STATS = 0x30,      // -> E_STATS
    M_TX_POWER = 0x34,   // dBm (int8): the radio's TX power (fw 0308; also set by M_SESSION) -> E_TXPOWER
    E_AP_READY = 0xA0, E_JOIN = 0xA1, E_CHECKIN = 0xA2, E_BLOCK = 0xA3, E_HEARD = 0xA4, E_IMG_MISSING = 0xA5,
    E_NEED_SESSION = 0xA6, E_PONG = 0xA7, E_LOG = 0xA8, E_AUTHFAIL = 0xA9, E_DISCOVER = 0xAA, E_ASSOC = 0xAB,
    E_OEPL1 = 0xAC,  // OEPL1 tag heard (listen only): mac[8] type rssi lqi channel payload...
    E_OTA = 0xAD,         // status offset(4) text: 0 ack (next offset), 1 done (rebooting), >= 2 error
    E_BLOCK_NEED = 0xAE,  // imageId(4) chunk(2) count: send these 1 KB chunks (M_IMG_PUT)
    E_TAG_EVICTED = 0xAF, // mac(8): the tag table was full, this least recently active tag was dropped
    E_STATS = 0xB0,       // counters, see engine.c
    E_TXPOWER = 0xB3,     // dBm (int8) the radio applied (after M_SESSION and M_TX_POWER)
};

extern uint8_t g_apMac[8];  // our 802.15.4 address, over-the-air byte order

// link.c
void linkInit(void);   // NVS config, link transports
void linkStart(void);  // reader tasks
bool linkSend(uint8_t type, const void *a, size_t alen, const void *b, size_t blen);  // to the coordinator, sealed
bool linkUp(void);
#define LINK_FRESH_S 30
bool linkFresh(void);  // linkUp() and a coordinator record within LINK_FRESH_S
void linkLog(const char *fmt, ...);
extern uint32_t linkBadFrames;  // link frames dropped (CRC or overflow) since the last M_STATS

// engine.c
void engineInit(void);                           // 802.15.4 up
void engineStart(void);                          // radio task
void engineHandle(const uint8_t *m, size_t n);  // a message from the coordinator
void engineLinkDown(void);
uint32_t msNow(void);  // ms since boot, never 0

// apota.c: firmware update over the coordinator link, with rollback
void otaBootCheck(void);                            // at boot: is this a new image on trial?
void otaSessionUp(void);                            // a coordinator session: the new image works, keep it
bool otaHandle(const uint8_t *m, size_t n, bool viaUsb);  // M_OTA_*; true if it was one
uint8_t otaState(void);                             // 0 normal, 1 on trial (rolls back without a coordinator)
extern const char apMarker[];

static inline uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static inline uint16_t rd16(const uint8_t *p) { return p[0] | (p[1] << 8); }
static inline void wr32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static inline void wr16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }

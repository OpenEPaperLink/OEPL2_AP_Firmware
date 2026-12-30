// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
// Measuring channels (M_SCAN): how much energy there is, and which 802.15.4 frames of others. One short visit to a
// channel at a time: first listening for frames, then taking energy samples. The engine lock is held while the radio is
// on another channel, so nothing is sent there. With tags attached the visits are short and far apart, and not while a
// tag is being served: a tag tries a check-in three times within about 20 ms.
#include <string.h>

#include "ap.h"

#define BUSY_DBM (-75)      // the level at which the radio's clear-channel assessment calls a channel busy
#define TAGS_SLICE_MS 20    // limits with tags attached
#define TAGS_GAP_MS 1000
#define TAGS_QUIET_MS 200   // no frame of an own tag for this long

typedef struct {
    uint32_t frames, airUs;
    int8_t max;
} Group;
enum { G_ZIGBEE, G_THREAD, G_OEPL2, GROUPS };

static struct { uint32_t mask; uint16_t perChannel, gap; uint8_t slice; } req;
static volatile uint32_t gen;  // counts M_SCANs: a running scan stops when it changes
static bool running;           // under the engine lock
static volatile bool listening;
static Group grp[GROUPS];

// a frame heard while measuring. known: sent by a tag in our table
void HAL_ISR scanFrame(const uint8_t *f, size_t len, int8_t rssi, bool known) {
    if (!listening || known) return;
    Group *g = &grp[G_ZIGBEE];
    if ((f[0] & 7) == 1 && (f[1] & 0x0C) && len >= 5 && f[3] == (OEPL2_PAN & 0xFF) && f[4] == OEPL2_PAN >> 8)
        g = &grp[G_OEPL2];
    else if ((f[0] & 0x08) || (f[1] & 0x30))
        g = &grp[G_THREAD];  // MAC security or a frame version after 2003: not Zigbee
    g->frames++;
    g->airUs += (len + 2 + 6) * 32;  // FCS; preamble, SFD and length
    if (rssi > g->max) g->max = rssi;
}

static uint16_t cap16(uint32_t v) { return v > 0xFFFF ? 0xFFFF : v; }

static void report(uint8_t ch, uint8_t flags, uint32_t listenMs, const uint32_t *hist, uint32_t busy, int32_t sum, int8_t max) {
    uint8_t r[40] = {ch, flags};
    uint32_t n = 0;
    for (int i = 0; i < 8; i++) n += hist[i];
    wr16(r + 2, cap16(listenMs));
    wr16(r + 4, cap16(n));
    wr16(r + 6, cap16(busy));
    r[8] = (uint8_t)(n ? sum / (int32_t)n : -128);
    r[9] = (uint8_t)max;
    for (int i = 0; i < 8; i++) r[10 + i] = n ? (hist[i] * 255 + n / 2) / n : 0;
    for (int i = 0; i < GROUPS; i++) {
        wr16(r + 18 + 7 * i, cap16(grp[i].frames));
        wr32(r + 20 + 7 * i, grp[i].airUs);
        r[24 + 7 * i] = (uint8_t)grp[i].max;
    }
    linkSend(E_SCAN, r, sizeof(r), NULL, 0);
}

static void scanChannel(uint8_t ch, bool last, uint32_t mine) {
    uint32_t hist[8] = {0}, busy = 0, listenMs = 0, spentMs = 0;
    int32_t sum = 0;
    int8_t max = -128;
    bool own = false;
    memset(grp, 0, sizeof(grp));
    for (int i = 0; i < GROUPS; i++) grp[i].max = -128;
    while (spentMs < req.perChannel && gen == mine) {
        bool tags = engineLockQuiet(TAGS_QUIET_MS);
        uint8_t slice = tags && req.slice > TAGS_SLICE_MS ? TAGS_SLICE_MS : req.slice;
        uint16_t gap = tags && req.gap < TAGS_GAP_MS ? TAGS_GAP_MS : req.gap;
        own = ch == engineChannel();
        if (!own) {
            engineAway(true);
            halRadioChannel(ch);
        } else
            engineUnlock();  // frames come in as always
        uint32_t t0 = msNow();
        listening = true;
        vTaskDelay(pdMS_TO_TICKS(slice * 6 / 10));
        listening = false;
        listenMs += msNow() - t0;
        while (msNow() - t0 < slice) {
            if (own) engineLock();
            int8_t e = halRadioEnergy();
            if (own) engineUnlock();
            if (e > -128) {
                int b = e < -95 ? 0 : (e + 95) / 10 + 1;
                hist[b > 7 ? 7 : b]++;
                busy += e >= BUSY_DBM;
                sum += e;
                if (e > max) max = e;
            }
            halDelayUs(150);
        }
        if (own) {
            halRadioReceive();
        } else {
            halRadioChannel(engineChannel());
            engineAway(false);
            engineUnlock();
        }
        spentMs += msNow() - t0;
        vTaskDelay(pdMS_TO_TICKS(gap));
    }
    if (gen != mine && !spentMs) return;
    engineLock();
    report(ch, own | (last || gen != mine) << 1 | (gen != mine) << 2, listenMs, hist, busy, sum, max);
    engineUnlock();
}

static void scanTask(void *arg) {
    (void)arg;
    for (;;) {
        engineLock();
        uint32_t mine = gen, mask = req.mask;
        if (!mask) {
            running = false;
            engineUnlock();
            vTaskDelete(NULL);
            return;
        }
        engineUnlock();
        for (uint8_t ch = 11; ch <= 26 && gen == mine; ch++)
            if (mask >> ch & 1) scanChannel(ch, !(mask >> ch >> 1), mine);
        engineLock();
        if (gen == mine) req.mask = 0;
        engineUnlock();
    }
}

// M_SCAN, under the engine lock: mask(4) msPerChannel(2) slice gap(2). mask 0 stops
void scanHandle(const uint8_t *m, size_t n) {
    if (n < 10) return;
    gen++;
    req.mask = rd32(m + 1) & 0x07FFF800;
    req.perChannel = rd16(m + 5);
    req.slice = m[7] < 5 ? 5 : m[7] > 100 ? 100 : m[7];
    req.gap = rd16(m + 8) < 5 ? 5 : rd16(m + 8);
    if (!req.perChannel) req.mask = 0;
    if (!req.mask || running) return;
    running = xTaskCreate(scanTask, "scan", HAL_STACK(3072), NULL, 8, NULL) == pdPASS;
    if (!running) {  // a small heap (EFR32MG21): borrow chunk-cache buffers for the scan's stack
        int lent = engineLendChunks(4);
        running = lent && xTaskCreate(scanTask, "scan", HAL_STACK(3072), NULL, 8, NULL) == pdPASS;
        if (running) linkLog("scan: %d image-cache KB lent to the measurement", lent);
    }
    if (!running) linkLog("scan: no memory for its task: channel measurement not started");
}

bool scanActive(void) { return running; }

void scanStop(void) {  // the coordinator is gone; under the engine lock
    gen++;
    req.mask = 0;
}

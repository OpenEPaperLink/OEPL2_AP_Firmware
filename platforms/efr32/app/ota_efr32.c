// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
// Firmware update storage for core/ota.c. The update file (layout.h: ImgHeader + application) is stored in the NEW
// slot; stage2 installs it at the next start, and puts the old application back if this one is not confirmed.
#include <stdio.h>
#include <string.h>

#include "ap.h"
#include "em_msc.h"
#include "layout.h"

#define ST ((const UpState *)STATE_ADDR)
#define SET(flag) (ST->flag != UP_ERASED)
void sha256(const uint8_t *m, size_t n, uint8_t out[32]);

static uint32_t total, written;  // of the file
static uint8_t tail[4];          // bytes that don't fill a flash word yet
static uint32_t erasedTo;

static bool flWrite(uint32_t addr, const void *d, size_t n) { return MSC_WriteWord((uint32_t *)addr, d, n) == mscReturnOk; }

bool halOtaOnTrial(void) { return ST->magic == UP_MAGIC && SET(booted) && !SET(confirmed) && !SET(rolledBack); }
void halOtaConfirm(void) {
    uint32_t v = UP_DONE;
    flWrite(STATE_ADDR + offsetof(UpState, confirmed), &v, 4);
}

int halOtaBegin(uint32_t size, char *msg, size_t mn) {
    if (halOtaOnTrial()) {
        snprintf(msg, mn, "this firmware is on trial itself: not confirmed yet");
        return 2;
    }
    if (size <= sizeof(ImgHeader) || size > SLOT_SIZE || (size & 3)) {
        snprintf(msg, mn, "image size does not fit the update slot");
        return 2;
    }
    total = size;
    written = erasedTo = 0;
    return 0;
}

int halOtaCheckHead(const uint8_t *d, size_t n, char *msg, size_t mn) {
    ImgHeader h;
    memcpy(&h, d, n < sizeof(h) ? n : sizeof(h));
    if (n < sizeof(h) || memcmp(h.magic, IMG_MAGIC, 8) || h.headerSize != sizeof(h)) {
        snprintf(msg, mn, "not an EFR32 update image (oepl2-ap-mg....bin)");
        return 3;
    }
    if (h.chip != AP_CHIP || h.loadAddr != EXEC_ADDR) {
        snprintf(msg, mn, "image is for an EFR32MG%u at %08lx, this AP is an EFR32MG%u", h.chip, (unsigned long)h.loadAddr, AP_CHIP);
        return 3;
    }
    if (h.size != total - sizeof(h)) {
        snprintf(msg, mn, "image size does not match its header");
        return 3;
    }
    return 0;
}

bool halOtaWrite(uint32_t off, const uint8_t *d, size_t n) {
    uint32_t w[64];
    if (off != written || off + n > total) return false;
    while (erasedTo < off + n) {
        if (MSC_ErasePage((uint32_t *)(NEW_ADDR + erasedTo)) != mscReturnOk) return false;
        erasedTo += PAGE_SIZE;
    }
    while (n) {
        size_t have = written & 3, k = sizeof(w) - have;
        uint32_t at = NEW_ADDR + (written & ~3u);
        if (k > n) k = n;
        memcpy(w, tail, have);
        memcpy((uint8_t *)w + have, d, k);
        size_t full = (have + k) & ~3u;
        if (full && !flWrite(at, w, full)) return false;
        memcpy(tail, (uint8_t *)w + full, have + k - full);
        written += k;
        d += k;
        n -= k;
    }
    return true;
}

bool halOtaRead(uint32_t off, uint8_t *d, size_t n) {
    if (off + n > (written & ~3u)) return false;
    memcpy(d, (const void *)(NEW_ADDR + off), n);
    return true;
}
void halOtaAbort(void) { total = 0; }

int halOtaEnd(char *msg, size_t mn) {
    const ImgHeader *h = (const ImgHeader *)NEW_ADDR;
    const uint32_t *app = (const uint32_t *)(NEW_ADDR + sizeof(*h));
    uint8_t d[32];
    UpState s;
    uint32_t zero = 0;
    sha256((const uint8_t *)app, h->size, d);
    if (memcmp(d, h->sha256, 32)) {
        snprintf(msg, mn, "image verification failed (SHA-256)");
        return 3;
    }
    if (app[0] <= RAM_ADDR || app[0] > RAM_ADDR + RAM_BYTES || app[1] <= EXEC_ADDR || app[1] >= EXEC_ADDR + h->size) {
        snprintf(msg, mn, "image does not start with a vector table");
        return 3;
    }
    memset(&s, 0xFF, sizeof(s));
    s.magic = UP_MAGIC;
    s.size = h->size;
    memcpy(s.sha256, h->sha256, 32);
    // First make the old state invalid: a page that lost power while it was erased can hold anything
    if (ST->magic == UP_MAGIC) flWrite(STATE_ADDR, &zero, 4);
    if (MSC_ErasePage((uint32_t *)STATE_ADDR) != mscReturnOk || !flWrite(STATE_ADDR, &s, offsetof(UpState, req)) ||
        !flWrite(STATE_ADDR + offsetof(UpState, req), &zero, 4) || memcmp(ST, &s, offsetof(UpState, req))) {
        snprintf(msg, mn, "could not write the update state");
        return 2;
    }
    snprintf(msg, mn, "the update slot");
    return 0;
}

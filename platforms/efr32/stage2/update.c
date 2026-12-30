// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#include "update.h"

#include <string.h>

#define ST ((const UpState *)flAt(STATE_ADDR))
#define SET(flag) (ST->flag != UP_ERASED)

static bool mark(size_t off) {
    uint32_t v = UP_DONE;
    return flWrite(STATE_ADDR + off, &v, 4);
}
#define MARK(flag) mark(offsetof(UpState, flag))

// NEW holds the image the application asked to install, complete and undamaged
static bool newOk(void) {
    const ImgHeader *h = (const ImgHeader *)flAt(NEW_ADDR);
    uint8_t d[32];
    if (memcmp(h->magic, IMG_MAGIC, 8) || h->chip != AP_CHIP || h->headerSize != sizeof(*h) || h->loadAddr != EXEC_ADDR)
        return false;
    if (h->size != ST->size || h->size < 256 || h->size > SLOT_SIZE - sizeof(*h) || (h->size & 3)) return false;
    if (memcmp(h->sha256, ST->sha256, 32)) return false;
    sha256(flAt(NEW_ADDR + sizeof(*h)), h->size, d);
    return !memcmp(d, h->sha256, 32);
}

// Copy page by page, skipping pages that are right already: after a power loss it goes on where it was
static bool copy(uint32_t dst, uint32_t src, uint32_t n) {
    static uint8_t buf[1024];
    for (uint32_t p = 0; p < n; p += PAGE_SIZE) {
        uint32_t len = n - p < PAGE_SIZE ? n - p : PAGE_SIZE;
        for (int tries = 0; memcmp(flAt(dst + p), flAt(src + p), len); tries++) {
            if (tries == 3 || !flErase(dst + p)) return false;
            for (uint32_t o = 0; o < len; o += sizeof(buf)) {
                uint32_t k = len - o < sizeof(buf) ? len - o : sizeof(buf);
                memcpy(buf, flAt(src + p + o), k);
                if (!flWrite(dst + p + o, buf, k)) return false;
            }
        }
    }
    return true;
}

UpResult upRun(void) {
    if (ST->magic != UP_MAGIC || !SET(req) || SET(confirmed) || SET(rolledBack)) return UP_BOOT;
    if (!SET(saved)) {
        if (!newOk()) {  // EXEC is untouched
            MARK(rolledBack);
            return UP_BOOT;
        }
        if (!copy(OLD_ADDR, EXEC_ADDR, SLOT_SIZE)) return UP_BOOT;  // no way back: don't start
        if (!MARK(saved)) return UP_BOOT;
    }
    if (!SET(installed) && newOk() && copy(EXEC_ADDR, NEW_ADDR + sizeof(ImgHeader), ST->size)) MARK(installed);
    // started only once "booted" is on record: otherwise a crash would start it again and again
    if (SET(installed) && !SET(booted) && MARK(booted)) return UP_BOOT_TRIAL;
    if (!copy(EXEC_ADDR, OLD_ADDR, SLOT_SIZE)) return UP_BROKEN;
    MARK(rolledBack);
    return UP_BOOT;
}

// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
// AP firmware update over the coordinator link (OEPL2_Protocol spec/12-ap-link.md, "AP firmware update over the
// link"), so an AP behind a UART/TCP bridge never needs USB again. Safety, in order:
//   1. the image must be for this chip (halOtaCheckHead) and carry an OEPL2 AP marker (AP_MARKER);
//   2. received over a UART session, it must keep this build's link (same UART, pins, baud): otherwise the AP
//      could never be reached again. Over USB any link description is fine, as every build with USB keeps it;
//   3. the platform verifies the image (halOtaEnd) before it is made the boot image;
//   4. the new image boots on trial: it keeps itself only once a coordinator session is up. Without one within
//      OTA_TRIAL_S it restarts, and the platform goes back to the previous image (rollback).
#include <stdio.h>
#include <string.h>

#include "ap.h"

static const char *TAG = "ota";
#ifndef OTA_TRIAL_S
#define OTA_TRIAL_S 120
#endif
#define TRIAL_STACK HAL_STACK(2048)

__attribute__((used)) const char apMarker[] = AP_MARKER;

static uint32_t mSize, mGot;
static bool mActive;
static volatile bool mTrial;

uint8_t otaState(void) { return mTrial ? 1 : 0; }
size_t otaTrialMemory(void) { return mTrial ? TRIAL_STACK * sizeof(StackType_t) : 0; }

static void trialTask(void *arg) {
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(OTA_TRIAL_S * 1000));
    if (mTrial) {
        HAL_LOGE(TAG, "new firmware got no coordinator session in %d s: rolling back", OTA_TRIAL_S);
        halRestart();  // still not confirmed: the previous image boots
    }
    vTaskDelete(NULL);
}

void otaBootCheck(void) {
    if (halOtaOnTrial()) {
        mTrial = true;
        HAL_LOGW(TAG, "running new firmware on trial: needs a coordinator session within %d s", OTA_TRIAL_S);
        xTaskCreate(trialTask, "otatrial", TRIAL_STACK, NULL, 5, NULL);
    }
}

void otaSessionUp(void) {
#ifdef OEPL2_TEST_NO_CONFIRM  // rollback test build: never keeps itself
    return;
#endif
    if (!mTrial) return;
    mTrial = false;
    halOtaConfirm();
    linkLog("new firmware %s confirmed (coordinator session up): kept", apMarker);
}

static void reply(uint8_t status, uint32_t off, const char *text) {
    uint8_t r[5 + 120];
    size_t tl = text ? strlen(text) : 0;
    if (tl > 120) tl = 120;
    r[0] = status;
    wr32(r + 1, off);
    if (tl) memcpy(r + 5, text, tl);
    linkSend(E_OTA, r, 5 + tl, NULL, 0);
}

static void fail(uint8_t status, const char *text) {
    if (mActive) halOtaAbort();
    mActive = false;
    HAL_LOGW(TAG, "update refused: %s", text);
    reply(status, mGot, text);
}

// "OEPL2-AP/<chip>/<link>/<hex4>" followed by a NUL. Parses into chip, link; false if p is not a valid marker
static bool parseMarker(const char *p, size_t avail, char *chip, char *link, char *ver) {
    const char *q = p + 9, *e;
    size_t n;
    if (avail < 9 + 2 + 1 + 3 + 1 + 4 + 1 || memcmp(p, "OEPL2-AP/", 9)) return false;
    e = memchr(q, '/', 8);
    if (!e || e == q) return false;
    n = e - q;
    memcpy(chip, q, n);
    chip[n] = 0;
    q = e + 1;
    e = memchr(q, '/', avail - (q - p) < 40 ? avail - (q - p) : 40);
    if (!e || e == q) return false;
    n = e - q;
    memcpy(link, q, n);
    link[n] = 0;
    q = e + 1;
    if ((size_t)(q - p) + 5 > avail || q[4] != 0) return false;
    for (int i = 0; i < 4; i++)
        if (!((q[i] >= '0' && q[i] <= '9') || (q[i] >= 'a' && q[i] <= 'f'))) return false;
    memcpy(ver, q, 4);
    ver[4] = 0;
    return true;
}

// look for the marker in the written image (read back from flash)
static bool findMarker(char *chip, char *link, char *ver) {
    static uint8_t buf[1024 + 64];
    size_t keep = 0;
    for (uint32_t off = 0; off < mGot; off += 1024) {
        size_t n = mGot - off < 1024 ? mGot - off : 1024;
        if (!halOtaRead(off, buf + keep, n)) return false;
        size_t tot = keep + n;
        for (size_t i = 0; i + 9 <= tot; i++)
            if (buf[i] == 'O' && parseMarker((const char *)buf + i, tot - i, chip, link, ver)) return true;
        keep = tot < 64 ? tot : 64;  // a marker may straddle two reads
        memmove(buf, buf + tot - keep, keep);
    }
    return false;
}

bool otaHandle(const uint8_t *m, size_t n, bool viaUsb) {
    char msg[200];
    int e;
    switch (m[0]) {
        case M_OTA_BEGIN:
            if (n < 5) return true;
            if (mActive) halOtaAbort();
            mActive = false;
            mGot = 0;
            mSize = rd32(m + 1);
            if ((e = halOtaBegin(mSize, msg, sizeof(msg)))) {
                fail(e, msg);
                return true;
            }
            mActive = true;
            HAL_LOGI(TAG, "update: %lu bytes", (unsigned long)mSize);
            reply(0, 0, NULL);
            return true;
        case M_OTA_DATA: {
            if (n < 5 || !mActive) {
                if (!mActive) reply(2, 0, "no update in progress");
                return true;
            }
            uint32_t off = rd32(m + 1);
            size_t dl = n - 5;
            if (off != mGot) {  // a lost or repeated record: tell the coordinator where we are
                reply(0, mGot, NULL);
                return true;
            }
            if (off + dl > mSize) {
                fail(2, "more data than announced");
                return true;
            }
            if (off == 0 && (e = halOtaCheckHead(m + 5, dl, msg, sizeof(msg)))) {
                fail(e, msg);
                return true;
            }
            if (!halOtaWrite(off, m + 5, dl)) {
                fail(2, "flash write failed");
                return true;
            }
            mGot += dl;
            reply(0, mGot, NULL);
            return true;
        }
        case M_OTA_END: {
            char chip[8], link[40], ver[5], where[80];
            bool reboot = n >= 2 && m[1];
            if (!mActive || mGot != mSize) {
                fail(2, "image incomplete");
                return true;
            }
            if (!findMarker(chip, link, ver)) {
                fail(3, "no OEPL2 AP marker in the image: not OEPL2 AP firmware");
                return true;
            }
            if (strcmp(chip, AP_CHIP_NAME)) {
                snprintf(msg, sizeof msg, "image is OEPL2 AP firmware for %s, this AP is %s", chip, AP_CHIP_NAME);
                fail(3, msg);
                return true;
            }
            if (!viaUsb && strcmp(link, AP_LINK_DESC)) {
                snprintf(msg, sizeof msg, "image links over '%s', this AP is reached over '%s': refused", link,
                         AP_LINK_DESC);
                fail(4, msg);
                return true;
            }
            mActive = false;
            if ((e = halOtaEnd(where, sizeof(where)))) {
                reply(e, mGot, where);
                return true;
            }
            snprintf(msg, sizeof msg, "%s/%s/%s in %s, %s", chip, link, ver, where,
                     reboot ? "rebooting (on trial until a coordinator session)" : "active at next boot");
            reply(1, mGot, msg);
            HAL_LOGW(TAG, "update done: %s", msg);
            if (reboot) {
                vTaskDelay(pdMS_TO_TICKS(300));  // let the answer leave
                halRestart();
            }
            return true;
        }
    }
    return false;
}

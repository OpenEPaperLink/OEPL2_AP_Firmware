// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
// AP firmware update over the coordinator link (OEPL2_Protocol spec/12-ap-link.md, "AP firmware update over the link"), so an AP behind a UART/TCP bridge
// never needs USB again. Safety, in order:
//   1. the image must be for this chip (image header chip id) and carry an OEPL2 AP marker (AP_MARKER);
//   2. received over a UART session, it must keep this build's link (same UART, pins, baud): otherwise the AP
//      could never be reached again. Over USB any link description is fine, as every build keeps USB;
//   3. ESP-IDF verifies the image (checksum, SHA-256) before it is made the boot image;
//   4. the new image boots on trial: it keeps itself only once a coordinator session is up. Without one within
//      OTA_TRIAL_S it reboots, and the bootloader goes back to the previous image (rollback).
#include <stdio.h>
#include <string.h>

#include "ap.h"
#include "esp_app_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "ota";
#define OTA_TRIAL_S 120

__attribute__((used)) const char apMarker[] = AP_MARKER;

static esp_ota_handle_t mHandle;
static const esp_partition_t *mPart;
static uint32_t mSize, mGot;
static bool mActive;
static volatile bool mTrial;

uint8_t otaState(void) { return mTrial ? 1 : 0; }

static void trialTask(void *arg) {
    vTaskDelay(pdMS_TO_TICKS(OTA_TRIAL_S * 1000));
    if (mTrial) {
        ESP_LOGE(TAG, "new firmware got no coordinator session in %d s: rolling back", OTA_TRIAL_S);
        esp_restart();  // still pending verification: the bootloader boots the previous image
    }
    vTaskDelete(NULL);
}

void otaBootCheck(void) {
    esp_ota_img_states_t st;
    const esp_partition_t *run = esp_ota_get_running_partition();
    if (run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        mTrial = true;
        ESP_LOGW(TAG, "running new firmware on trial (%s): needs a coordinator session within %d s", run->label,
                 OTA_TRIAL_S);
        xTaskCreate(trialTask, "otatrial", 2048, NULL, 5, NULL);
    }
    ESP_LOGI(TAG, "%s in %s", apMarker, run ? run->label : "?");
}

void otaSessionUp(void) {
#ifdef OEPL2_TEST_NO_CONFIRM  // rollback test build: never keeps itself
    return;
#endif
    if (!mTrial) return;
    mTrial = false;
    esp_ota_mark_app_valid_cancel_rollback();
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
    if (mActive) esp_ota_abort(mHandle);
    mActive = false;
    ESP_LOGW(TAG, "update refused: %s", text);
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
    static uint8_t buf[4096 + 64];
    size_t keep = 0;
    for (uint32_t off = 0; off < mGot; off += 4096) {
        size_t n = mGot - off < 4096 ? mGot - off : 4096;
        if (esp_partition_read(mPart, off, buf + keep, n) != ESP_OK) return false;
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
    switch (m[0]) {
        case M_OTA_BEGIN: {
            if (n < 5) return true;
            if (mActive) esp_ota_abort(mHandle);
            mActive = false;
            mGot = 0;
            mSize = rd32(m + 1);
            mPart = esp_ota_get_next_update_partition(NULL);
            if (!mPart) {
                fail(2, "no update partition (flash this AP once over USB with the two-slot partition table)");
                return true;
            }
            if (mSize < sizeof(esp_image_header_t) || mSize > mPart->size) {
                fail(2, "image size does not fit the update partition");
                return true;
            }
            if (esp_ota_begin(mPart, OTA_WITH_SEQUENTIAL_WRITES, &mHandle) != ESP_OK) {
                fail(2, "esp_ota_begin failed");
                return true;
            }
            mActive = true;
            ESP_LOGI(TAG, "update: %lu bytes into %s", (unsigned long)mSize, mPart->label);
            reply(0, 0, NULL);
            return true;
        }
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
            if (off == 0) {
                const esp_image_header_t *h = (const esp_image_header_t *)(m + 5);
                if (dl < sizeof(*h) || h->magic != ESP_IMAGE_HEADER_MAGIC) {
                    fail(3, "not an ESP32 application image");
                    return true;
                }
                if (h->chip_id != CONFIG_IDF_FIRMWARE_CHIP_ID) {
                    snprintf(msg, sizeof msg, "image is for chip id %04x, this AP is an ESP32-%s (%04x)", h->chip_id,
                             AP_CHIP_NAME, CONFIG_IDF_FIRMWARE_CHIP_ID);
                    fail(3, msg);
                    return true;
                }
            }
            if (esp_ota_write(mHandle, m + 5, dl) != ESP_OK) {
                fail(2, "flash write failed");
                return true;
            }
            mGot += dl;
            reply(0, mGot, NULL);
            return true;
        }
        case M_OTA_END: {
            char chip[8], link[40], ver[5];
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
                snprintf(msg, sizeof msg, "image links over '%s', this AP is reached over '%s': refused (do it over USB)",
                         link, AP_LINK_DESC);
                fail(4, msg);
                return true;
            }
            esp_err_t e = esp_ota_end(mHandle);  // verifies checksum and SHA-256
            mActive = false;
            if (e != ESP_OK) {
                snprintf(msg, sizeof msg, "image verification failed (%s)", esp_err_to_name(e));
                reply(3, mGot, msg);
                return true;
            }
            if (esp_ota_set_boot_partition(mPart) != ESP_OK) {
                reply(2, mGot, "could not select the new image");
                return true;
            }
            snprintf(msg, sizeof msg, "%s/%s/%s in %s, %s", chip, link, ver, mPart->label,
                     reboot ? "rebooting (on trial until a coordinator session)" : "active at next boot");
            reply(1, mGot, msg);
            ESP_LOGW(TAG, "update done: %s", msg);
            if (reboot) {
                vTaskDelay(pdMS_TO_TICKS(300));  // let the answer leave
                esp_restart();
            }
            return true;
        }
    }
    return false;
}

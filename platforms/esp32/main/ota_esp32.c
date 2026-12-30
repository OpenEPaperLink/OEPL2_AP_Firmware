// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
// Firmware update storage for core/ota.c: ESP-IDF's two app slots with rollback.
#include <stdio.h>
#include <string.h>

#include "ap.h"
#include "esp_app_format.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"

static esp_ota_handle_t mHandle;
static const esp_partition_t *mPart;

bool halOtaOnTrial(void) {
    esp_ota_img_states_t st;
    const esp_partition_t *run = esp_ota_get_running_partition();
    return run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
}

void halOtaConfirm(void) { esp_ota_mark_app_valid_cancel_rollback(); }

int halOtaBegin(uint32_t size, char *msg, size_t mn) {
    mPart = esp_ota_get_next_update_partition(NULL);
    if (!mPart) {
        snprintf(msg, mn, "no update partition (flash this AP once over USB with the two-slot partition table)");
        return 2;
    }
    if (size < sizeof(esp_image_header_t) || size > mPart->size) {
        snprintf(msg, mn, "image size does not fit the update partition");
        return 2;
    }
    if (esp_ota_begin(mPart, OTA_WITH_SEQUENTIAL_WRITES, &mHandle) != ESP_OK) {
        snprintf(msg, mn, "esp_ota_begin failed");
        return 2;
    }
    return 0;
}

int halOtaCheckHead(const uint8_t *d, size_t n, char *msg, size_t mn) {
    const esp_image_header_t *h = (const esp_image_header_t *)d;
    if (n < sizeof(*h) || h->magic != ESP_IMAGE_HEADER_MAGIC) {
        snprintf(msg, mn, "not an ESP32 application image");
        return 3;
    }
    if (h->chip_id != CONFIG_IDF_FIRMWARE_CHIP_ID) {
        snprintf(msg, mn, "image is for chip id %04x, this AP is an ESP32-%s (%04x)", h->chip_id, AP_CHIP_NAME,
                 CONFIG_IDF_FIRMWARE_CHIP_ID);
        return 3;
    }
    return 0;
}

bool halOtaWrite(uint32_t off, const uint8_t *d, size_t n) { return esp_ota_write(mHandle, d, n) == ESP_OK; }
bool halOtaRead(uint32_t off, uint8_t *d, size_t n) { return esp_partition_read(mPart, off, d, n) == ESP_OK; }
void halOtaAbort(void) { esp_ota_abort(mHandle); }

int halOtaEnd(char *msg, size_t mn) {
    esp_err_t e = esp_ota_end(mHandle);  // verifies checksum and SHA-256
    if (e != ESP_OK) {
        snprintf(msg, mn, "image verification failed (%s)", esp_err_to_name(e));
        return 3;
    }
    if (esp_ota_set_boot_partition(mPart) != ESP_OK) {
        snprintf(msg, mn, "could not select the new image");
        return 2;
    }
    snprintf(msg, mn, "%s", mPart->label);
    return 0;
}

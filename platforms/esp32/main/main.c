// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
// OEPL2 access point (ESP32-C6 / H2): 802.15.4 to the tags, USB serial/JTAG or UART to the coordinator.
#include "ap.h"
#include "esp_log.h"
#include "nvs_flash.h"

void app_main(void) {
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    otaBootCheck();  // a new image on trial reboots into the old one unless a coordinator session comes up
    engineInit();  // first: 802.15.4 up and our address known
    linkInit();
    engineStart();
    linkStart();
    ESP_LOGI("main", "OEPL2 AP %04x up", AP_FW_VERSION);
}

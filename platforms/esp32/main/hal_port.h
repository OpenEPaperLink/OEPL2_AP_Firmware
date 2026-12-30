// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#pragma once
// The ESP32-C6 / H2 side of core/hal.h: OS, logging, AES, identity and limits.
#include "aes/esp_aes.h"  // the hardware AES (mbedtls 4 dropped the classic API; this is the port layer underneath)
#include "esp_attr.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#define HAL_ISR IRAM_ATTR
#define HAL_STACK(bytes) (bytes)
#define HAL_LOGI ESP_LOGI
#define HAL_LOGW ESP_LOGW
#define HAL_LOGE ESP_LOGE

typedef esp_aes_context HalAes;
static inline void halAesInit(HalAes *c, const uint8_t key[16]) {
    esp_aes_init(c);
    esp_aes_setkey(c, key, 128);
}
static inline void halAesEnc(HalAes *c, const uint8_t in[16], uint8_t out[16]) {
    esp_aes_crypt_ecb(c, ESP_AES_ENCRYPT, in, out);
}
static inline void halAesFree(HalAes *c) { esp_aes_free(c); }

#if CONFIG_IDF_TARGET_ESP32C6
#define AP_CHIP 6
#define AP_CHIP_NAME "c6"
#define AP_MAX_TAGS 2048
#define AP_MAX_CHUNKS 96
#elif CONFIG_IDF_TARGET_ESP32H2
#define AP_CHIP 2
#define AP_CHIP_NAME "h2"
#define AP_MAX_TAGS 1024
#define AP_MAX_CHUNKS 48
#else
#error "unsupported chip"
#endif
#define AP_HEAP_RESERVE (96 * 1024)  // for the radio, link and crypto buffers
#define AP_RX_QUEUE 32

// How this build reaches the coordinator. An update over the link must keep it (core/ota.c): an AP behind a UART
// bridge that boots firmware without that UART is lost until someone plugs in USB.
#define AP_STR_(x) #x
#define AP_STR(x) AP_STR_(x)
#if CONFIG_OEPL2_LINK_UART
#define AP_LINK_DESC "uart" AP_STR(CONFIG_OEPL2_UART_NUM) "-" AP_STR(CONFIG_OEPL2_UART_TX) "-" AP_STR(CONFIG_OEPL2_UART_RX) "-" AP_STR(CONFIG_OEPL2_UART_BAUD)
#define AP_LINK_PORTS 2
#if CONFIG_OEPL2_UART_BAUD < 400000
#define AP_NEED_REPEAT_MS 300  // a 1 KB chunk takes 90 ms at 115200 baud
#endif
#else
#define AP_LINK_DESC "usb"
#define AP_LINK_PORTS 1
#endif

#if CONFIG_OEPL2_OEPL1
#define AP_OEPL1 1
#else
#define AP_OEPL1 0
#endif

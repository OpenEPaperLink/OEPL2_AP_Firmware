// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
// Coordinator link: USB serial/JTAG (and optionally a hardware UART), SLIP framing, PSK secure channel, provisioning.
// No Wi-Fi: a C6 sharing its radio between Wi-Fi and 802.15.4 measured badly (docs/measurements.md); TCP belongs on a bridge.
#include <string.h>

#include "ap.h"
#include "crypto.h"
#include "driver/uart.h"
#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "sdkconfig.h"

static const char *TAG = "link";

#define SLIP_END 0xC0
#define SLIP_ESC 0xDB
#define SLIP_ESC_END 0xDC
#define SLIP_ESC_ESC 0xDD
#define FRAME_MAX 1400

// ---- configuration (NVS) -----------------------------------------------------------------------------------------
static char cfgName[33];
static uint8_t cfgPsk[16];
static bool cfgHasPsk;

static void cfgLoad(void) {
    nvs_handle_t h;
    size_t n;
    cfgName[0] = 0;
    cfgHasPsk = false;
    if (nvs_open("oepl2", NVS_READONLY, &h) != ESP_OK) return;
    n = sizeof(cfgName);
    nvs_get_str(h, "name", cfgName, &n);
    n = sizeof(cfgPsk);
    cfgHasPsk = nvs_get_blob(h, "psk", cfgPsk, &n) == ESP_OK && n == 16;
    nvs_close(h);
}

static bool cfgSave(void) {
    nvs_handle_t h;
    if (nvs_open("oepl2", NVS_READWRITE, &h) != ESP_OK) return false;
    nvs_erase_key(h, "ssid");  // leftovers of the Wi-Fi experiment
    nvs_erase_key(h, "pass");
    nvs_set_str(h, "name", cfgName);
    if (cfgHasPsk) nvs_set_blob(h, "psk", cfgPsk, 16);
    bool ok = nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

// ---- channels ----------------------------------------------------------------------------------------------------
typedef enum { CH_USB, CH_UART } ChanKind;

typedef struct {
    ChanKind kind;
    uint8_t buf[FRAME_MAX];
    size_t len;
    bool esc, ovf;
    int state;  // 0 idle, 1 keys derived (waiting for SESSION), 2 established
    uint8_t kc2a[16], ka2c[16];
    uint32_t rxCtr, txCtr;
    bool rxAny;
} Chan;

static Chan usbChan = {.kind = CH_USB};
#if CONFIG_OEPL2_LINK_UART
static Chan uartChan = {.kind = CH_UART};
#endif
static Chan *active;
static SemaphoreHandle_t sendLock;

static uint16_t crc16(const uint8_t *d, size_t n) {
    uint16_t c = 0xFFFF;
    while (n--) {
        c ^= (uint16_t)(*d++) << 8;
        for (int i = 0; i < 8; i++) c = (c & 0x8000) ? (c << 1) ^ 0x1021 : c << 1;
    }
    return c;
}

static void rawWrite(Chan *c, const uint8_t *p, size_t n) {
    if (c->kind == CH_USB) usb_serial_jtag_write_bytes(p, n, pdMS_TO_TICKS(100));
#if CONFIG_OEPL2_LINK_UART
    else uart_write_bytes(CONFIG_OEPL2_UART_NUM, p, n);
#endif
}

// SLIP-encode cmd|a|b|crc and write it (caller holds sendLock)
static void frameWrite(Chan *c, uint8_t cmd, const uint8_t *a, size_t alen, const uint8_t *b, size_t blen) {
    static uint8_t out[2 * FRAME_MAX + 8];
    size_t o = 0;
    uint16_t crc = 0xFFFF;
    const uint8_t *parts[3] = {&cmd, a, b};
    size_t lens[3] = {1, alen, blen};
    uint8_t tail[2];
    out[o++] = SLIP_END;
#define PUT(x)                                                                         \
    do {                                                                               \
        uint8_t _v = (x);                                                              \
        if (_v == SLIP_END) { out[o++] = SLIP_ESC; out[o++] = SLIP_ESC_END; }          \
        else if (_v == SLIP_ESC) { out[o++] = SLIP_ESC; out[o++] = SLIP_ESC_ESC; }     \
        else out[o++] = _v;                                                            \
    } while (0)
    for (int k = 0; k < 3; k++)
        for (size_t i = 0; i < lens[k]; i++) {
            uint8_t v = parts[k][i];
            PUT(v);
            crc ^= (uint16_t)v << 8;
            for (int j = 0; j < 8; j++) crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1;
        }
    tail[0] = crc;
    tail[1] = crc >> 8;
    PUT(tail[0]);
    PUT(tail[1]);
    out[o++] = SLIP_END;
#undef PUT
    rawWrite(c, out, o);
}

static void plainSend(Chan *c, uint8_t cmd, const void *p, size_t n) {
    xSemaphoreTake(sendLock, portMAX_DELAY);
    frameWrite(c, cmd, p, n, NULL, 0);
    xSemaphoreGive(sendLock);
}

static void sealedSend(Chan *c, const uint8_t *msg, size_t n) {
    static uint8_t rec[FRAME_MAX];
    uint8_t nonce[13] = {2};
    if (n + 4 + MIC_LEN > sizeof(rec)) return;
    wr32(rec, c->txCtr);
    memcpy(nonce + 1, rec, 4);
    uint8_t aad[5] = {L_SEALED, rec[0], rec[1], rec[2], rec[3]};
    ccmSeal(c->ka2c, nonce, aad, 5, msg, n, rec + 4);
    c->txCtr++;
    frameWrite(c, L_SEALED, rec, 4 + n + MIC_LEN, NULL, 0);
}

static volatile int64_t lastRecordUs;  // last authenticated record from the coordinator

bool linkUp(void) { return active && active->state == 2; }

// Serve tags only while a coordinator is demonstrably alive: it pings every 5 s. Without one (it went down, or this AP
// was powered up on its own) the AP stays silent, so tags move to an AP that is managed.
bool linkFresh(void) { return linkUp() && esp_timer_get_time() - lastRecordUs < (int64_t)LINK_FRESH_S * 1000000; }

bool linkSend(uint8_t type, const void *a, size_t alen, const void *b, size_t blen) {
    static uint8_t msg[FRAME_MAX];
    bool ok = false;
    if (1 + alen + blen > sizeof(msg) - 16) return false;
    xSemaphoreTake(sendLock, portMAX_DELAY);
    if (active && active->state == 2) {
        msg[0] = type;
        if (alen) memcpy(msg + 1, a, alen);
        if (blen) memcpy(msg + 1 + alen, b, blen);
        sealedSend(active, msg, 1 + alen + blen);
        ok = true;
    }
    xSemaphoreGive(sendLock);
    return ok;
}

void linkLog(const char *fmt, ...) {
    char s[160];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s, sizeof(s), fmt, ap);
    va_end(ap);
    ESP_LOGI(TAG, "%s", s);
    if (n > 0) linkSend(E_LOG, s, n < (int)sizeof(s) ? n : sizeof(s) - 1, NULL, 0);
}

static void deriveKeys(Chan *c, const uint8_t *nc, const uint8_t *ns) {
    uint8_t m[48];
    memcpy(m, "OEPL2-LINK-C2A\0\0", 16);
    memcpy(m + 16, nc, 16);
    memcpy(m + 32, ns, 16);
    cbcMac(cfgPsk, m, 48, c->kc2a);
    memcpy(m, "OEPL2-LINK-A2C\0\0", 16);
    cbcMac(cfgPsk, m, 48, c->ka2c);
}

static void handleConfigSet(Chan *c, const uint8_t *p, size_t n) {
    uint8_t r[9];
    size_t o = 0;
    while (o + 2 <= n) {
        uint8_t t = p[o], l = p[o + 1];
        const uint8_t *v = p + o + 2;
        if (o + 2 + l > n) break;
        if (t == 3 && l == 16) { memcpy(cfgPsk, v, 16); cfgHasPsk = true; }
        if (t == 4 && l < sizeof(cfgName)) { memcpy(cfgName, v, l); cfgName[l] = 0; }
        o += 2 + l;
    }
    memcpy(r, g_apMac, 8);
    r[8] = cfgSave() ? 0 : 1;
    plainSend(c, L_CONFIG_OK, r, 9);
}

static void handleConfigGet(Chan *c) {
    uint8_t r[8 + 1 + 1 + 4 + 2 + 1];
    memset(r, 0, sizeof(r));
    memcpy(r, g_apMac, 8);
    r[8] = cfgHasPsk;
    // r[9] (Wi-Fi state) and r[10..13] (IP) stay 0: no Wi-Fi in this firmware
    wr16(r + 14, AP_FW_VERSION);
    r[16] = AP_CHIP;
    plainSend(c, L_CONFIG_INFO, r, sizeof(r));
}

static void handleFrame(Chan *c, uint8_t *p, size_t n) {
    switch (p[0]) {
        case L_HELLO: {
            uint8_t r[1 + 8 + 16 + 2], ns[16];
            if (n < 18 || !cfgHasPsk) {
                plainSend(c, L_ERROR, "no psk", 6);
                return;
            }
            xSemaphoreTake(sendLock, portMAX_DELAY);
            if (active == c) {
                active = NULL;
                engineLinkDown();
            }
            xSemaphoreGive(sendLock);
            esp_fill_random(ns, 16);
            deriveKeys(c, p + 2, ns);
            c->rxCtr = c->txCtr = 0;
            c->rxAny = false;
            c->state = 1;
            r[0] = 2;
            memcpy(r + 1, g_apMac, 8);
            memcpy(r + 9, ns, 16);
            wr16(r + 25, AP_FW_VERSION);
            plainSend(c, L_HELLO_AP, r, sizeof(r));
            break;
        }
        case L_CONFIG_SET:
            if (c->kind == CH_USB) handleConfigSet(c, p + 1, n - 1);  // provisioning: physical access only
            break;
        case L_CONFIG_GET:
            if (c->kind == CH_USB) handleConfigGet(c);
            break;
        case L_SEALED: {
            static uint8_t msg[FRAME_MAX];
            uint8_t nonce[13] = {1};
            uint32_t ctr;
            if (c->state < 1 || n < 1 + 4 + MIC_LEN + 1) return;
            ctr = rd32(p + 1);
            if (c->rxAny && ctr <= c->rxCtr) return;
            memcpy(nonce + 1, p + 1, 4);
            uint8_t aad[5] = {L_SEALED, p[1], p[2], p[3], p[4]};
            size_t mlen = n - 5 - MIC_LEN;
            if (!ccmOpen(c->kc2a, nonce, aad, 5, p + 5, mlen, msg)) {
                ESP_LOGW(TAG, "sealed record failed authentication");
                if (c->state == 1) c->state = 0;  // wrong PSK: the coordinator has to start over
                return;
            }
            c->rxCtr = ctr;
            c->rxAny = true;
            if (c == active || c->state == 1) lastRecordUs = esp_timer_get_time();
            if (c->state == 1) {
                if (msg[0] != M_SESSION) return;
                xSemaphoreTake(sendLock, portMAX_DELAY);
                if (active && active != c) active->state = 0;  // the newest coordinator session wins
                c->state = 2;
                active = c;
                xSemaphoreGive(sendLock);
                ESP_LOGI(TAG, "coordinator session on %s", c->kind == CH_USB ? "USB" : "UART");
            }
            if (msg[0] == M_SESSION) otaSessionUp();  // a new image on trial has proven it reaches the coordinator
            if (!otaHandle(msg, mlen, c->kind == CH_USB)) engineHandle(msg, mlen);
            break;
        }
    }
}

static void rxBytes(Chan *c, const uint8_t *d, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint8_t b = d[i];
        if (b == SLIP_END) {
            if (c->len >= 3 && !c->ovf) {
                uint16_t crc = crc16(c->buf, c->len - 2);
                if ((crc & 0xFF) == c->buf[c->len - 2] && (crc >> 8) == c->buf[c->len - 1]) handleFrame(c, c->buf, c->len - 2);
                else linkBadFrames++;
            } else if (c->ovf) {
                linkBadFrames++;
            }
            c->len = 0;
            c->esc = c->ovf = false;
            continue;
        }
        if (c->esc) {
            b = b == SLIP_ESC_END ? SLIP_END : b == SLIP_ESC_ESC ? SLIP_ESC : b;
            c->esc = false;
        } else if (b == SLIP_ESC) {
            c->esc = true;
            continue;
        }
        if (c->len < sizeof(c->buf)) c->buf[c->len++] = b;
        else c->ovf = true;
    }
}

uint32_t linkBadFrames;

static void usbTask(void *arg) {
    static uint8_t in[256];
    for (;;) {
        int got = usb_serial_jtag_read_bytes(in, sizeof(in), portMAX_DELAY);
        if (got > 0) rxBytes(&usbChan, in, got);
    }
}

#if CONFIG_OEPL2_LINK_UART
static void uartTask(void *arg) {
    static uint8_t in[256];
    for (;;) {
        int got = uart_read_bytes(CONFIG_OEPL2_UART_NUM, in, sizeof(in), pdMS_TO_TICKS(20));
        if (got > 0) rxBytes(&uartChan, in, got);
    }
}
#endif

void linkInit(void) {
    sendLock = xSemaphoreCreateMutex();
    cfgLoad();
    // The driver's RX interrupt drops what does not fit in this buffer (it ignores xRingbufferSendFromISR's result).
    // While the engine serves a block burst it holds its lock for up to ~200 ms and this task waits for it in
    // engineHandle(), so the buffer must hold the chunks the coordinator may send meanwhile: one E_BLOCK_NEED run is
    // up to 8 KB. 2 KB lost chunks on the H2 (a tag then waited ~250 ms for the AP to ask again)
    usb_serial_jtag_driver_config_t uc = {.rx_buffer_size = AP_CHIP == 6 ? 16384 : 8192, .tx_buffer_size = 4096};
    usb_serial_jtag_driver_install(&uc);
#if CONFIG_OEPL2_LINK_UART
    uart_config_t u = {.baud_rate = CONFIG_OEPL2_UART_BAUD, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,
                       .stop_bits = UART_STOP_BITS_1, .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT};
    uart_driver_install(CONFIG_OEPL2_UART_NUM, 4096, 4096, 0, NULL, 0);
    uart_param_config(CONFIG_OEPL2_UART_NUM, &u);
    uart_set_pin(CONFIG_OEPL2_UART_NUM, CONFIG_OEPL2_UART_TX, CONFIG_OEPL2_UART_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
#endif
    ESP_LOGI(TAG, "psk %s, name '%s'", cfgHasPsk ? "set" : "NOT SET", cfgName);
}

void linkStart(void) {
    xTaskCreate(usbTask, "usb", 4096, NULL, 9, NULL);
#if CONFIG_OEPL2_LINK_UART
    xTaskCreate(uartTask, "uart", 4096, NULL, 9, NULL);
#endif
}

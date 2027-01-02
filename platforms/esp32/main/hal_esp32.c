// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
// The ESP32-C6 / H2 side of core/hal.h: time, settings (NVS), the 802.15.4 radio, and the link ports (USB serial/JTAG
// and optionally a hardware UART).
#include <string.h>

#include "ap.h"
#include "driver/uart.h"
#include "driver/usb_serial_jtag.h"
#include "esp_ieee802154.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"

// ---- system
int64_t halUs(void) { return esp_timer_get_time(); }
void halDelayUs(uint32_t us) { esp_rom_delay_us(us); }
uint32_t halRandom(void) { return esp_random(); }
void halRandomBytes(void *p, size_t n) { esp_fill_random(p, n); }
size_t halFreeHeap(void) { return esp_get_free_heap_size(); }
void halRestart(void) { esp_restart(); }

// ---- settings (NVS)
void halCfgLoad(ApCfg *c) {
    nvs_handle_t h;
    size_t n;
    memset(c, 0, sizeof(*c));
    if (nvs_open("oepl2", NVS_READONLY, &h) != ESP_OK) return;
    n = sizeof(c->name);
    nvs_get_str(h, "name", c->name, &n);
    n = sizeof(c->psk);
    c->hasPsk = nvs_get_blob(h, "psk", c->psk, &n) == ESP_OK && n == 16;
    nvs_close(h);
}

bool halCfgSave(const ApCfg *c) {
    nvs_handle_t h;
    if (nvs_open("oepl2", NVS_READWRITE, &h) != ESP_OK) return false;
    nvs_erase_key(h, "ssid");  // leftovers of the Wi-Fi experiment
    nvs_erase_key(h, "pass");
    bool ok = nvs_set_str(h, "name", c->name) == ESP_OK;
    if (c->hasPsk) {
        ok = nvs_set_blob(h, "psk", c->psk, 16) == ESP_OK && ok;
    } else {  // no key (a release, spec/12): it must be gone, or halCfgLoad() finds the old one at the next start
        esp_err_t e = nvs_erase_key(h, "psk");
        ok = (e == ESP_OK || e == ESP_ERR_NVS_NOT_FOUND) && ok;
    }
    ok = nvs_commit(h) == ESP_OK && ok;
    nvs_close(h);
    return ok;
}

// ---- radio
static SemaphoreHandle_t txSem;
static volatile int txResult;

void IRAM_ATTR esp_ieee802154_receive_done(uint8_t *frame, esp_ieee802154_frame_info_t *info) {
    uint8_t len = frame[0];
    bool w = false;
    if (len >= 5 && len <= 127) w = engineRxIsr(frame + 1, len - 2, info->rssi, info->lqi, esp_timer_get_time());
    esp_ieee802154_receive_handle_done(frame);
    portYIELD_FROM_ISR(w);
}

void IRAM_ATTR esp_ieee802154_transmit_done(const uint8_t *frame, const uint8_t *ack, esp_ieee802154_frame_info_t *ai) {
    BaseType_t w = pdFALSE;
    if (ack) esp_ieee802154_receive_handle_done(ack);
    txResult = HAL_TX_OK;
    xSemaphoreGiveFromISR(txSem, &w);
    portYIELD_FROM_ISR(w);
}

void IRAM_ATTR esp_ieee802154_transmit_failed(const uint8_t *frame, esp_ieee802154_tx_error_t e) {
    BaseType_t w = pdFALSE;
    txResult = e == ESP_IEEE802154_TX_ERR_NO_ACK ? HAL_TX_NO_ACK : HAL_TX_FAIL;
    xSemaphoreGiveFromISR(txSem, &w);
    portYIELD_FROM_ISR(w);
}

static SemaphoreHandle_t edSem;
static volatile int8_t edDbm;

void IRAM_ATTR esp_ieee802154_energy_detect_done(int8_t dbm) {
    BaseType_t w = pdFALSE;
    edDbm = dbm;
    xSemaphoreGiveFromISR(edSem, &w);
    portYIELD_FROM_ISR(w);
}

int8_t halRadioEnergy(void) {  // frames are not received meanwhile
    xSemaphoreTake(edSem, 0);
    if (esp_ieee802154_energy_detect(8) != ESP_OK) return -128;  // 8 symbols, 128 us
    return xSemaphoreTake(edSem, pdMS_TO_TICKS(5)) == pdTRUE ? edDbm : -128;
}

int halRadioTx(const uint8_t *f, size_t len, bool cca) {
    static uint8_t buf[128];
    if (len > 125) return HAL_TX_REFUSED;  // 127 with the FCS: longer overruns buf and isn't a valid PHR
    buf[0] = len + 2;
    memcpy(buf + 1, f, len);
    xSemaphoreTake(txSem, 0);
    if (esp_ieee802154_transmit(buf, cca) != ESP_OK) return HAL_TX_REFUSED;
    if (xSemaphoreTake(txSem, pdMS_TO_TICKS(30)) != pdTRUE) return HAL_TX_FAIL;
    return txResult;
}

void halRadioReceive(void) { esp_ieee802154_receive(); }

void halRadioChannel(uint8_t channel) {
    esp_ieee802154_set_channel(channel);
    esp_ieee802154_receive();
}

int8_t halRadioTxPowerGet(void) { return esp_ieee802154_get_txpower(); }
int8_t halRadioTxPower(int8_t dbm) {
    esp_ieee802154_set_txpower(dbm);
    return esp_ieee802154_get_txpower();
}

void halRadioInit(uint8_t ownMac[8], uint8_t channel) {
    uint8_t mac[8], rev[8];
    txSem = xSemaphoreCreateBinary();
    edSem = xSemaphoreCreateBinary();
    esp_ieee802154_enable();
    esp_read_mac(mac, ESP_MAC_IEEE802154);
    for (int i = 0; i < 8; i++) rev[7 - i] = mac[i];
    esp_ieee802154_set_extended_address(rev);
    esp_ieee802154_get_extended_address(ownMac);
    esp_ieee802154_set_short_address(0xFFFE);
    esp_ieee802154_set_panid(OEPL2_PAN);
    esp_ieee802154_set_promiscuous(true);  // also hear tags talking to other APs (roaming RSSI)
    esp_ieee802154_set_coordinator(false);
    esp_ieee802154_set_rx_when_idle(true);
    esp_ieee802154_set_channel(channel);
    esp_ieee802154_set_txpower(10);
    esp_ieee802154_receive();
}

// ---- link ports
static void usbWrite(const uint8_t *p, size_t n) { usb_serial_jtag_write_bytes(p, n, pdMS_TO_TICKS(100)); }
#if CONFIG_OEPL2_LINK_UART
static void uartWrite(const uint8_t *p, size_t n) { uart_write_bytes(CONFIG_OEPL2_UART_NUM, p, n); }
#endif

const HalLinkPort halLinkPorts[AP_LINK_PORTS] = {
    {"USB", true, usbWrite},
#if CONFIG_OEPL2_LINK_UART
    {"UART", false, uartWrite},
#endif
};

static void usbTask(void *arg) {
    static uint8_t in[256];
    for (;;) {
        int got = usb_serial_jtag_read_bytes(in, sizeof(in), portMAX_DELAY);
        if (got > 0) linkRx(0, in, got);
    }
}

#if CONFIG_OEPL2_LINK_UART
static void uartTask(void *arg) {
    static uint8_t in[256];
    for (;;) {
        int got = uart_read_bytes(CONFIG_OEPL2_UART_NUM, in, sizeof(in), pdMS_TO_TICKS(20));
        if (got > 0) linkRx(1, in, got);
    }
}
#endif

void halLinkInit(void) {
    // The driver's RX interrupt drops what does not fit in this buffer (it ignores xRingbufferSendFromISR's result).
    // While the engine serves a block burst it holds its lock for up to ~200 ms and this task waits for it in
    // engineHandle(), so the buffer must hold the chunks the coordinator may send meanwhile: one E_BLOCK_NEED run is
    // up to 8 KB. 2 KB lost chunks on the H2 (a tag then waited ~250 ms for the AP to ask again)
    usb_serial_jtag_driver_config_t uc = {.rx_buffer_size = AP_CHIP == 6 ? 16384 : 8192, .tx_buffer_size = 4096};
    usb_serial_jtag_driver_install(&uc);
#if CONFIG_OEPL2_LINK_UART
    uart_config_t u = {.baud_rate = CONFIG_OEPL2_UART_BAUD, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,
                       .stop_bits = UART_STOP_BITS_1, .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT};
    // the same receive room as USB: one E_BLOCK_NEED run (up to 8 KB) can arrive while the reader waits for the engine
    uart_driver_install(CONFIG_OEPL2_UART_NUM, AP_CHIP == 6 ? 16384 : 8192, 4096, 0, NULL, 0);
    uart_param_config(CONFIG_OEPL2_UART_NUM, &u);
    uart_set_pin(CONFIG_OEPL2_UART_NUM, CONFIG_OEPL2_UART_TX, CONFIG_OEPL2_UART_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
#endif
}

void halLinkStart(void) {
    xTaskCreate(usbTask, "usb", 5120, NULL, 9, NULL);
#if CONFIG_OEPL2_LINK_UART
    xTaskCreate(uartTask, "uart", 5120, NULL, 9, NULL);
#endif
}

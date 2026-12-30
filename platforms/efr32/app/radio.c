// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
// The 802.15.4 radio, on Silicon Labs' RAIL 3
#include <string.h>

#include "ap.h"
#include "em_cmu.h"
#include "em_core.h"
#include "em_gpio.h"
#include "em_system.h"
#include "platform.h"
#include "sl_rail.h"
#include "sl_rail_ieee802154.h"
#include "sl_rail_util_compatible_pa.h"
#include "sl_rail_util_pa_conversions.h"

#define RX_FIFO 1024  // about 8 full frames, while interrupts are held off
#define RX_PACKETS 16
#define ACK_WAIT_TICKS 3  // 2 to 3 ms after the frame was sent. A ZBS243's ACK is complete after 0.6 ms
SL_RAIL_DECLARE_FIFO_BUFFER(rxFifo, RX_FIFO);
SL_RAIL_DECLARE_FIFO_BUFFER(txFifo, 256);
static sl_rail_packet_queue_entry_t rxPackets[RX_PACKETS];

static sl_rail_handle_t rail;
static SemaphoreHandle_t txSem, lock;  // lock: RAIL calls from the engine and from houseTask
static volatile int txResult;
static volatile bool txWantsAck, txBusy, calNeeded;
// In promiscuous mode RAIL doesn't recognise the ACK for a frame we sent, so its own ACK wait is not used
static volatile bool ackWait, ackSeen;
static volatile uint8_t ackSeq;
#ifdef ACK_DIAG  // ACK matching diagnostics, reported to the coordinator every 10 s while ACKs go missing
static volatile struct { uint32_t noAck, ackFrames, matched, late; uint8_t len, fcf0, fcf1, seq, want, waiting; int32_t dtUs, lateMinUs, lateMaxUs, okMaxUs; } ad;
static volatile int64_t txSentUs;
#endif
static uint8_t chan = 25;
static bool ready;

#ifdef RADIO_TRACE  // debugging: the last frames, to be read over SWD (docs/features.md does not list it)
struct trace { uint32_t us; uint8_t kind, seq, info; int8_t v; } volatile radioTrace[RADIO_TRACE];  // info: result or type
volatile uint32_t radioTraceN;
static void trace(uint8_t kind, uint8_t seq, uint8_t info, int8_t v) {
    CORE_DECLARE_IRQ_STATE;
    CORE_ENTER_ATOMIC();
    radioTrace[radioTraceN++ % RADIO_TRACE] = (struct trace){(uint32_t)halUs(), kind, seq, info, v};
    CORE_EXIT_ATOMIC();
}
#else
#define trace(kind, seq, info, v) ((void)0)
#endif

static void txEnd(int result, BaseType_t *w) {
    if (!txBusy) return;
    txBusy = false;
    txResult = result;
    xSemaphoreGiveFromISR(txSem, w);
}

static void onEvents(sl_rail_handle_t h, sl_rail_events_t ev) {  // interrupt context
    BaseType_t w = pdFALSE;
    if (ev & SL_RAIL_EVENT_TX_PACKET_SENT) {  // before the received frame: that may be its ACK
        trace('S', 0, txWantsAck, 0);
        if (txBusy) ackWait = txWantsAck;
#ifdef ACK_DIAG
        txSentUs = halUs();
#endif
        txEnd(HAL_TX_OK, &w);
    }
    if (ev & SL_RAIL_EVENT_RX_PACKET_RECEIVED) {
        sl_rail_rx_packet_info_t pi;
        sl_rail_rx_packet_details_t pd;
        static uint8_t f[128];
        sl_rail_rx_packet_handle_t p = sl_rail_get_rx_packet_info(h, SL_RAIL_RX_PACKET_HANDLE_NEWEST, &pi);
        if (p != SL_RAIL_RX_PACKET_HANDLE_INVALID && pi.packet_status == SL_RAIL_RX_PACKET_READY_SUCCESS &&
            pi.packet_bytes >= 1 + 3 && pi.packet_bytes <= sizeof(f) &&
            sl_rail_get_rx_packet_details(h, p, &pd) == SL_RAIL_STATUS_NO_ERROR &&
            sl_rail_copy_rx_packet(h, f, &pi) == SL_RAIL_STATUS_NO_ERROR) {
            // f = length byte (with FCS), then the frame; RAIL checked and dropped the FCS
            bool ack = ackWait && pi.packet_bytes == 1 + 3 && (f[1] & 7) == 2 && f[3] == ackSeq;
            trace(ack ? 'a' : 'r', f[3], f[1], pd.rssi_dbm);
#ifdef ACK_DIAG
            if ((f[1] & 7) == 2) {  // any ACK frame: what it looks like and when it came, matched or not
                ad.ackFrames++;
                if (ack) ad.matched++;
                ad.len = pi.packet_bytes; ad.fcf0 = f[1]; ad.fcf1 = f[2]; ad.seq = f[3]; ad.want = ackSeq;
                ad.waiting = ackWait; ad.dtUs = (int32_t)(halUs() - txSentUs);
                if (ack && ad.dtUs > ad.okMaxUs) ad.okMaxUs = ad.dtUs;
                if (!ack && f[3] == ackSeq && ad.dtUs < 100000) {  // the ACK for our last frame, after we stopped waiting
                    ad.late++;
                    if (!ad.lateMinUs || ad.dtUs < ad.lateMinUs) ad.lateMinUs = ad.dtUs;
                    if (ad.dtUs > ad.lateMaxUs) ad.lateMaxUs = ad.dtUs;
                }
            }
#endif
            if (ack) {
                ackWait = false;
                ackSeen = true;
                xSemaphoreGiveFromISR(txSem, &w);
            }
            if (engineRxIsr(f + 1, pi.packet_bytes - 1, pd.rssi_dbm, pd.lqi, halUs())) w = pdTRUE;
        }
    }
    if (ev & (SL_RAIL_EVENT_TX_ABORTED | SL_RAIL_EVENT_TX_BLOCKED | SL_RAIL_EVENT_TX_UNDERFLOW |
              SL_RAIL_EVENT_TX_CHANNEL_BUSY))
        txEnd(HAL_TX_FAIL, &w);
    if (ev & SL_RAIL_EVENT_CAL_NEEDED) calNeeded = true;
    portYIELD_FROM_ISR(w);
}

void radioSystemInit(void) {
    static const sl_rail_state_transitions_t toRx = {.success = SL_RAIL_RF_STATE_RX, .error = SL_RAIL_RF_STATE_RX};
    static const sl_rail_ieee802154_config_t cfg = {
        // sending ACKs ourselves is paused in halRadioInit(); ACKs for our own frames are matched in onEvents()
        .ack_config = {.enable = true, .ack_timeout_us = 672, .rx_transitions = toRx, .tx_transitions = toRx},
        // tx_to_rx: in RX well before an ACK can start. 802.15.4 sends ACKs 192 us after the frame, but some tags (88MZ100)
        // start earlier; at 182 us mg21 missed most of their ACKs and repeated every image part
#ifndef AP_TX_TO_RX_US
#define AP_TX_TO_RX_US 100
#endif
        .timings = {.idle_to_rx = 100, .tx_to_rx = AP_TX_TO_RX_US, .idle_to_tx = 100, .rx_to_tx = 192},
        .frames_mask = SL_RAIL_IEEE802154_ACCEPT_STANDARD_FRAMES,
        .promiscuous_mode = true,  // also hear tags talking to other APs (roaming RSSI)
    };
    sl_rail_config_t rc = {
        .events_callback = onEvents,
        .rx_packet_queue_entries = RX_PACKETS,
        .rx_fifo_bytes = RX_FIFO,
        .tx_fifo_bytes = 256,
        .p_rx_packet_queue = rxPackets,
        .p_rx_fifo_buffer = rxFifo,
        .p_tx_fifo_buffer = txFifo,
    };
    rail = SL_RAIL_EFR32_HANDLE;
    txSem = xSemaphoreCreateBinary();
    lock = xSemaphoreCreateMutex();
#ifdef BOARD_RF_SWITCH
    CMU_ClockEnable(cmuClock_GPIO, true);
    GPIO_PinModeSet(gpioPortB, 5, gpioModePushPull, 1);
#ifdef BOARD_ANTENNA_EXTERNAL
    GPIO_PinModeSet(gpioPortB, 4, gpioModePushPull, 1);
#else
    GPIO_PinModeSet(gpioPortB, 4, gpioModePushPull, 0);
#endif
#endif
    bool ok = sl_rail_init(&rail, &rc, NULL) == SL_RAIL_STATUS_NO_ERROR;
    ok = ok && sl_rail_config_cal(rail, SL_RAIL_CAL_ALL) == SL_RAIL_STATUS_NO_ERROR;
    sl_rail_util_pa_init();
    ok = ok && sl_rail_ieee802154_init(rail, &cfg) == SL_RAIL_STATUS_NO_ERROR;
    ok = ok && sl_rail_ieee802154_config_2p4_ghz_radio(rail) == SL_RAIL_STATUS_NO_ERROR;
    ok = ok && sl_rail_util_pa_post_init(rail, SL_RAIL_TX_PA_MODE_2P4_GHZ) == SL_RAIL_STATUS_NO_ERROR;
    if (!ok) halRestart();
}

void halRadioInit(uint8_t mac[8], uint8_t channel) {
    uint64_t u = SYSTEM_GetUnique();
    for (int i = 0; i < 8; i++) mac[i] = u >> (8 * i);
    chan = channel;
    sl_rail_ieee802154_set_long_address(rail, mac, 0);
    sl_rail_ieee802154_set_short_address(rail, 0xFFFE, 0);
    sl_rail_ieee802154_set_pan_id(rail, OEPL2_PAN, 0);
    sl_rail_pause_rx_auto_ack(rail, true);
    sl_rail_config_events(rail, SL_RAIL_EVENTS_ALL,
                          SL_RAIL_EVENT_RX_PACKET_RECEIVED | SL_RAIL_EVENT_TX_PACKET_SENT |
                              SL_RAIL_EVENT_TX_ABORTED | SL_RAIL_EVENT_TX_BLOCKED | SL_RAIL_EVENT_TX_UNDERFLOW |
                              SL_RAIL_EVENT_TX_CHANNEL_BUSY | SL_RAIL_EVENT_CAL_NEEDED);
    ready = true;
    halRadioTxPower(10);
    halRadioReceive();
}

int halRadioTx(const uint8_t *f, size_t len, bool cca) {
    static const sl_rail_csma_config_t one = SL_RAIL_CSMA_CONFIG_SINGLE_CCA;
    sl_rail_csma_config_t csma = one;
    uint8_t phr = len + 2;
    int r = HAL_TX_REFUSED;
    if (len > 125) return HAL_TX_REFUSED;
    csma.cca_threshold_dbm = -75;
    xSemaphoreTake(lock, portMAX_DELAY);
    ackWait = ackSeen = false;
    ackSeq = f[2];
    xSemaphoreTake(txSem, 0);
    sl_rail_write_tx_fifo(rail, &phr, 1, true);
    sl_rail_write_tx_fifo(rail, f, len, false);
    txWantsAck = f[0] & 0x20;
    txBusy = true;
    sl_rail_tx_options_t o = SL_RAIL_TX_OPTIONS_DEFAULT;
    sl_rail_status_t s = cca ? sl_rail_start_cca_csma_tx(rail, chan, o, &csma, NULL) : sl_rail_start_tx(rail, chan, o, NULL);
    if (s == SL_RAIL_STATUS_NO_ERROR) r = xSemaphoreTake(txSem, pdMS_TO_TICKS(30)) == pdTRUE ? txResult : HAL_TX_FAIL;
    if (r == HAL_TX_OK && txWantsAck) {
        if (!ackSeen) xSemaphoreTake(txSem, ACK_WAIT_TICKS);  // the ACK may have come before this task ran
        r = ackSeen ? HAL_TX_OK : HAL_TX_NO_ACK;
        ackWait = false;
#ifdef ACK_DIAG
        if (r == HAL_TX_NO_ACK) {
            static int64_t last;
            ad.noAck++;
            if (halUs() - last > 10000000) {
                last = halUs();
                linkLog("ackdiag: %lu no-ack, %lu ACK frames (%lu matched, max %ld us); %lu late ACKs for our frame %ld..%ld us "
                        "after TX end; last len %u fcf %02x%02x", (unsigned long)ad.noAck, (unsigned long)ad.ackFrames,
                        (unsigned long)ad.matched, (long)ad.okMaxUs, (unsigned long)ad.late, (long)ad.lateMinUs,
                        (long)ad.lateMaxUs, ad.len, ad.fcf1, ad.fcf0);
            }
        }
#endif
    }
#ifdef RADIO_TRACE  // a refusal: how loud is it, and is a frame coming in?
    if (r != HAL_TX_OK) {
        bool rx = (sl_rail_get_radio_state(rail) & SL_RAIL_RF_STATE_RX_ACTIVE) == SL_RAIL_RF_STATE_RX_ACTIVE;
        trace(rx ? 'B' : 'Q', f[2], r, sl_rail_get_rssi(rail, 100) / 4);
    }
#endif
    trace('E', f[2], r | (f[0] & 0x20), len);
    if (txBusy) {  // refused or stuck
        txBusy = false;
        sl_rail_idle(rail, SL_RAIL_IDLE_ABORT, true);
        sl_rail_start_rx(rail, chan, NULL);
    }
    xSemaphoreGive(lock);
    return r;
}

int8_t halRadioEnergy(void) {  // averaged over 8 symbols (128 us)
    xSemaphoreTake(lock, portMAX_DELAY);
    int16_t q = sl_rail_get_rssi(rail, 300);  // in 0.25 dBm
    xSemaphoreGive(lock);
    return q == SL_RAIL_RSSI_INVALID || q <= -127 * 4 ? -128 : q > 127 * 4 ? 127 : q / 4;
}

void halRadioReceive(void) {
    xSemaphoreTake(lock, portMAX_DELAY);
    if (!(sl_rail_get_radio_state(rail) & SL_RAIL_RF_STATE_RX)) sl_rail_start_rx(rail, chan, NULL);
    xSemaphoreGive(lock);
}

void halRadioChannel(uint8_t channel) {
    xSemaphoreTake(lock, portMAX_DELAY);
    chan = channel;
    sl_rail_idle(rail, SL_RAIL_IDLE, true);
    sl_rail_start_rx(rail, chan, NULL);
    xSemaphoreGive(lock);
}

int8_t halRadioTxPowerGet(void) {  // RAIL counts in 0.1 dBm
    int d = sl_rail_get_tx_power_dbm(rail);
    return (d + (d < 0 ? -5 : 5)) / 10;
}
int8_t halRadioTxPower(int8_t dbm) {
    xSemaphoreTake(lock, portMAX_DELAY);
    sl_rail_set_tx_power_dbm(rail, dbm * 10);
    xSemaphoreGive(lock);
    return halRadioTxPowerGet();
}

void radioHouse(void) {
    if (!ready) return;
    if (calNeeded) {  // after a change in temperature
        calNeeded = false;
        xSemaphoreTake(lock, portMAX_DELAY);
        sl_rail_calibrate(rail, NULL, SL_RAIL_CAL_ALL_PENDING);
        xSemaphoreGive(lock);
    }
    if (sl_rail_get_radio_state(rail) == SL_RAIL_RF_STATE_INACTIVE) halRadioReceive();
}

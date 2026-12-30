// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
// The coordinator link's UARTs. Receiving is done by DMA into a circular buffer, which a task empties every
// millisecond: no byte is lost while interrupts are held off or flash is being erased (updates). Sending goes through
// a ring buffer and the transmit interrupt.
#include <string.h>

#include "ap.h"
#include "em_cmu.h"
#include "em_gpio.h"
#include "em_ldma.h"
#include "em_usart.h"
#include "sl_core.h"
#if defined(EUSART_PRESENT)
#include "em_eusart.h"
#endif

// The engine can hold its lock for up to ~280 ms during a block burst, and the reader task may wait for it. What can
// arrive meanwhile is a block for another tag (4 KB and its headers) and some small messages
#define RX_PART 1024
#if AP_CHIP == 21
#define RX_PARTS 6
#else
#define RX_PARTS 16
#endif
#define RX_SIZE (RX_PART * RX_PARTS)
#define TX_SIZE 2048  // a power of 2

typedef struct {
    GPIO_Port_TypeDef port;
    uint8_t pin;
} Pin;
typedef struct {
    USART_TypeDef *usart;  // one of the two
#if defined(EUSART_PRESENT)
    EUSART_TypeDef *eusart;
#endif
    Pin tx, rx;
} UartCfg;
static const UartCfg U[AP_LINK_PORTS] = {BOARD_UARTS};

static uint8_t rxBuf[AP_LINK_PORTS][RX_SIZE], txBuf[AP_LINK_PORTS][TX_SIZE];
static LDMA_Descriptor_t desc[AP_LINK_PORTS][RX_PARTS];
static volatile uint32_t txIn[AP_LINK_PORTS], txOut[AP_LINK_PORTS];
static SemaphoreHandle_t txLock[AP_LINK_PORTS];

static void txIrq(int p) {
    const UartCfg *u = &U[p];
#if defined(EUSART_PRESENT)
    if (u->eusart) {
        while (txOut[p] != txIn[p] && (u->eusart->STATUS & EUSART_STATUS_TXFL))
            u->eusart->TXDATA = txBuf[p][txOut[p]++ % TX_SIZE];
        if (txOut[p] == txIn[p]) EUSART_IntDisable(u->eusart, EUSART_IEN_TXFL);
        EUSART_IntClear(u->eusart, EUSART_IF_TXFL);
        return;
    }
#endif
    while (txOut[p] != txIn[p] && (u->usart->STATUS & USART_STATUS_TXBL)) u->usart->TXDATA = txBuf[p][txOut[p]++ % TX_SIZE];
    if (txOut[p] == txIn[p]) USART_IntDisable(u->usart, USART_IEN_TXBL);
}

static void txKick(int p) {
    CORE_DECLARE_IRQ_STATE;
    CORE_ENTER_ATOMIC();
#if defined(EUSART_PRESENT)
    if (U[p].eusart)
        EUSART_IntEnable(U[p].eusart, EUSART_IEN_TXFL);
    else
#endif
        USART_IntEnable(U[p].usart, USART_IEN_TXBL);
    CORE_EXIT_ATOMIC();
}

static void uartWrite(int p, const uint8_t *d, size_t n) {
    xSemaphoreTake(txLock[p], portMAX_DELAY);
    while (n) {
        size_t room = TX_SIZE - (txIn[p] - txOut[p]);
        if (!room) {  // the UART always drains: no flow control
            vTaskDelay(1);
            continue;
        }
        if (room > n) room = n;
        for (size_t i = 0; i < room; i++) txBuf[p][(txIn[p] + i) % TX_SIZE] = d[i];
        __DMB();
        txIn[p] += room;
        d += room;
        n -= room;
        txKick(p);
    }
    xSemaphoreGive(txLock[p]);
}

static void write0(const uint8_t *d, size_t n) { uartWrite(0, d, n); }
#if AP_LINK_PORTS > 1
static void write1(const uint8_t *d, size_t n) { uartWrite(1, d, n); }
#endif
const HalLinkPort halLinkPorts[AP_LINK_PORTS] = {  // same order as BOARD_UARTS
#if AP_LINK_PORTS > 1
    {"USB", true, write0},
    {"UART", false, write1},
#else
    {"UART", false, write0},
#endif
};

void USART0_TX_IRQHandler(void) {
    for (int p = 0; p < AP_LINK_PORTS; p++)
        if (U[p].usart == USART0) txIrq(p);
}
#if defined(EUSART_PRESENT)
void EUSART1_TX_IRQHandler(void) {
    for (int p = 0; p < AP_LINK_PORTS; p++)
        if (U[p].eusart == EUSART1) txIrq(p);
}
#endif

static void openUart(int p) {
    const UartCfg *u = &U[p];
    LDMA_PeripheralSignal_t sig;
    const volatile void *src;
    GPIO_PinModeSet(u->tx.port, u->tx.pin, gpioModePushPull, 1);
    GPIO_PinModeSet(u->rx.port, u->rx.pin, gpioModeInputPull, 1);
#if defined(EUSART_PRESENT)
    if (u->eusart) {  // EUSART1
        EUSART_UartInit_TypeDef i = EUSART_UART_INIT_DEFAULT_HF;
        CMU_ClockEnable(cmuClock_EUSART1, true);
        i.baudrate = BOARD_BAUD;
        i.enable = eusartDisable;
        EUSART_UartInitHf(u->eusart, &i);
        GPIO->EUSARTROUTE[1].TXROUTE = (u->tx.port << _GPIO_EUSART_TXROUTE_PORT_SHIFT) | (u->tx.pin << _GPIO_EUSART_TXROUTE_PIN_SHIFT);
        GPIO->EUSARTROUTE[1].RXROUTE = (u->rx.port << _GPIO_EUSART_RXROUTE_PORT_SHIFT) | (u->rx.pin << _GPIO_EUSART_RXROUTE_PIN_SHIFT);
        GPIO->EUSARTROUTE[1].ROUTEEN = GPIO_EUSART_ROUTEEN_TXPEN | GPIO_EUSART_ROUTEEN_RXPEN;
        EUSART_Enable(u->eusart, eusartEnable);
        NVIC_EnableIRQ(EUSART1_TX_IRQn);
        sig = ldmaPeripheralSignal_EUSART1_RXFL;
        src = &u->eusart->RXDATA;
    } else
#endif
    {  // USART0
        USART_InitAsync_TypeDef i = USART_INITASYNC_DEFAULT;
        CMU_ClockEnable(cmuClock_USART0, true);
        i.baudrate = BOARD_BAUD;
        i.enable = usartDisable;
        USART_InitAsync(u->usart, &i);
        GPIO->USARTROUTE[0].TXROUTE = (u->tx.port << _GPIO_USART_TXROUTE_PORT_SHIFT) | (u->tx.pin << _GPIO_USART_TXROUTE_PIN_SHIFT);
        GPIO->USARTROUTE[0].RXROUTE = (u->rx.port << _GPIO_USART_RXROUTE_PORT_SHIFT) | (u->rx.pin << _GPIO_USART_RXROUTE_PIN_SHIFT);
        GPIO->USARTROUTE[0].ROUTEEN = GPIO_USART_ROUTEEN_TXPEN | GPIO_USART_ROUTEEN_RXPEN;
        USART_Enable(u->usart, usartEnable);
        NVIC_EnableIRQ(USART0_TX_IRQn);
        sig = ldmaPeripheralSignal_USART0_RXDATAV;
        src = &u->usart->RXDATA;
    }
    LDMA_TransferCfg_t t = LDMA_TRANSFER_CFG_PERIPHERAL(sig);
    for (int i = 0; i < RX_PARTS; i++) {
        LDMA_Descriptor_t d = LDMA_DESCRIPTOR_LINKREL_P2M_BYTE(src, rxBuf[p] + i * RX_PART, RX_PART, 1);
        d.xfer.doneIfs = 0;
        if (i == RX_PARTS - 1) d.xfer.linkAddr = -(RX_PARTS - 1) * 4;  // in words, relative: back to the first
        desc[p][i] = d;
    }
    LDMA_StartTransfer(p, &t, desc[p]);  // DMA channel = port number; nothing else here uses the DMA
}

void halLinkInit(void) {
    LDMA_Init_t li = LDMA_INIT_DEFAULT;
    CMU_ClockEnable(cmuClock_GPIO, true);
    LDMA_Init(&li);
    for (int p = 0; p < AP_LINK_PORTS; p++) {
        txLock[p] = xSemaphoreCreateMutex();
        openUart(p);
    }
}

static void rxTask(void *arg) {
    int p = (intptr_t)arg;
    uint32_t out = 0;
    for (;;) {
        // where the DMA writes next; between two descriptors it may point just past a part, hence the modulo
        uint32_t in = (LDMA->CH[p].DST - (uint32_t)rxBuf[p]) % RX_SIZE;
        if (in == out) {
            vTaskDelay(1);
            continue;
        }
        size_t n = in > out ? in - out : RX_SIZE - out;
        if (n > 256) n = 256;  // hand the space back in small steps
        linkRx(p, rxBuf[p] + out, n);
        out = (out + n) % RX_SIZE;
    }
}

void halLinkStart(void) {
    static const char *const names[] = {"link0", "link1"};
    for (int p = 0; p < AP_LINK_PORTS; p++) xTaskCreate(rxTask, names[p], 3072 / sizeof(StackType_t), (void *)(intptr_t)p, 9, NULL);
}

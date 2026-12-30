// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
// stage2: the first code after the Gecko bootloader. Runs the update state machine (update.c), then the application.
// No SDK code: only the device headers. It is never updated in the field, so it does as little as possible.
#include "em_device.h"
#include "update.h"

#define RESET_CAUSE ((volatile uint16_t *)RAM_ADDR)  // the Gecko bootloader's mailbox (btl_reset_info.h)
#define REASON_BOOTLOAD 0x0202u
#define REASON_VALID 0xF00Fu

const uint8_t *flAt(uint32_t addr) { return (const uint8_t *)addr; }

static bool flIdle(uint32_t mask, uint32_t value) {
    for (uint32_t n = 10000000; n; n--) {
        uint32_t s = MSC->STATUS;
        if (s & (MSC_STATUS_INVADDR | MSC_STATUS_LOCKED | MSC_STATUS_REGLOCK)) return false;
        if ((s & mask) == value) return true;
    }
    return false;
}

static void flOpen(bool open) {
#if defined(_CMU_CLKEN1_MASK)
    CMU->CLKEN1_SET = CMU_CLKEN1_MSC;
#endif
    MSC->LOCK = MSC_LOCK_LOCKKEY_UNLOCK;
    if (open)
        MSC->WRITECTRL_SET = MSC_WRITECTRL_WREN;
    else
        MSC->WRITECTRL_CLR = MSC_WRITECTRL_WREN;
}

bool flErase(uint32_t page) {
    flOpen(true);
    MSC->ADDRB = page;
    MSC->WRITECMD = MSC_WRITECMD_ERASEPAGE;
    __DSB();
    bool ok = flIdle(MSC_STATUS_BUSY, 0);
    flOpen(false);
    return ok;
}

bool flWrite(uint32_t addr, const void *data, size_t n) {
    const uint32_t *w = data;
    bool ok = true;
    flOpen(true);
    for (size_t i = 0; ok && i < n / 4; i++) {
        MSC->ADDRB = addr + 4 * i;
        ok = flIdle(MSC_STATUS_WDATAREADY, MSC_STATUS_WDATAREADY);
        if (ok) MSC->WDATA = w[i];
        MSC->WRITECMD = MSC_WRITECMD_WRITEEND;
        ok = ok && flIdle(MSC_STATUS_BUSY | MSC_STATUS_PENDING, 0);
    }
    flOpen(false);
    return ok;
}

static void watchdog(void) {  // 32 s: a new application that hangs before it starts its own is rolled back
#if defined(_CMU_CLKEN0_WDOG0_MASK)
    CMU->CLKEN0_SET = CMU_CLKEN0_WDOG0;
#endif
    CMU->WDOG0CLKCTRL = CMU_WDOG0CLKCTRL_CLKSEL_ULFRCO;
    WDOG0->CFG = WDOG_CFG_PERSEL_SEL12
#if defined(WDOG_CFG_EM1RUN)
                 | WDOG_CFG_EM1RUN
#endif
        ;
    WDOG0->EN_SET = WDOG_EN_EN;
}

static void __attribute__((noreturn)) toBootloader(void) {
    RESET_CAUSE[0] = REASON_BOOTLOAD;
    RESET_CAUSE[1] = REASON_VALID;
    __DSB();
    NVIC_SystemReset();
}

static void __attribute__((noreturn)) toApp(void) {
    const uint32_t *v = (const uint32_t *)EXEC_ADDR;
    if (v[0] <= RAM_ADDR || v[0] > RAM_ADDR + RAM_BYTES || v[1] <= EXEC_ADDR || v[1] >= EXEC_ADDR + SLOT_SIZE) toBootloader();
    SCB->VTOR = EXEC_ADDR;
    __DSB();
    __ISB();
    __asm volatile("msr msp, %0\n bx %1" : : "r"(v[0]), "r"(v[1]));
    __builtin_unreachable();
}

void *memcpy(void *d, const void *s, size_t n) {
    for (size_t i = 0; i < n; i++) ((volatile uint8_t *)d)[i] = ((const uint8_t *)s)[i];
    return d;
}
void *memset(void *d, int c, size_t n) {
    for (size_t i = 0; i < n; i++) ((volatile uint8_t *)d)[i] = c;
    return d;
}
void *memmove(void *d, const void *s, size_t n) {
    if (d <= s) return memcpy(d, s, n);
    while (n--) ((volatile uint8_t *)d)[n] = ((const uint8_t *)s)[n];
    return d;
}
int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *x = a, *y = b;
    for (; n; n--, x++, y++)
        if (*x != *y) return *x - *y;
    return 0;
}

void __attribute__((noreturn)) stage2(void) {
    extern uint32_t _bss, _ebss;
    __disable_irq();
    for (uint32_t *p = &_bss; p < &_ebss; p++) *p = 0;
    UpResult r = upRun();
    if (r == UP_BROKEN) toBootloader();
    if (r == UP_BOOT_TRIAL) watchdog();
    __enable_irq();
    toApp();
}
static void fault(void) { NVIC_SystemReset(); }

extern uint32_t _stack;
__attribute__((section(".vectors"), used)) void (*const vectors[16])(void) = {
    (void (*)(void)) & _stack, stage2, fault, fault, fault, fault, fault, fault, 0, 0, 0, fault, fault, 0, fault, fault,
};

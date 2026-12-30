// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
// The EFR32 side of core/hal.h: time, randomness, the watchdog, start-up. Radio: radio.c, link:
// uart.c, settings: settings.c, updates: ota_efr32.c
#include <string.h>

#include "ap.h"
#include "em_device.h"
#include "em_gpio.h"
#include "em_cmu.h"
#include "em_msc.h"
#include "em_system.h"
#include "em_wdog.h"
#include "layout.h"
#include "platform.h"
#include "sl_core.h"
#include "sl_memory_manager.h"
#include "sl_rail.h"
#include "sl_se_manager.h"
#include "sl_se_manager_entropy.h"
#include "sl_udelay.h"

#if FLASH_BASE != FLASH_START || FLASH_SIZE != FLASH_BYTES || FLASH_PAGE_SIZE != PAGE_SIZE || SRAM_SIZE != RAM_BYTES
#error "layout.h does not match this chip"
#endif

// ---- system
int64_t halUs(void) {  // RAIL's 32-bit microsecond clock wraps every 71 minutes; houseTask reads it every second
    static uint32_t last, high;
    CORE_DECLARE_IRQ_STATE;
    CORE_ENTER_CRITICAL();
    uint32_t t = sl_rail_get_time(SL_RAIL_EFR32_HANDLE);
    if (t < last) high++;
    last = t;
    int64_t r = ((int64_t)high << 32) | t;
    CORE_EXIT_CRITICAL();
    return r;
}
void halDelayUs(uint32_t us) { sl_udelay_wait(us); }

void halRandomBytes(void *p, size_t n) {  // the secure engine's true random number generator
    sl_se_command_context_t c;
    if (sl_se_init_command_context(&c) != SL_STATUS_OK || sl_se_get_random(&c, p, n) != SL_STATUS_OK) halRestart();
    sl_se_deinit_command_context(&c);
}

uint32_t halRandom(void) {  // xorshift32, seeded from the generator above
    static uint32_t x;
    if (!x) halRandomBytes(&x, 4);
    uint32_t v = x ? x : 1;
    v ^= v << 13;
    v ^= v >> 17;
    v ^= v << 5;
    return x = v;
}

size_t halFreeHeap(void) { return sl_memory_get_free_heap_size(); }
void halRestart(void) { NVIC_SystemReset(); }

// A crash is a restart: during the trial of new firmware that brings the previous one back
void HardFault_Handler(void) { NVIC_SystemReset(); }
void vApplicationStackOverflowHook(TaskHandle_t t, char *name) {
    (void)t, (void)name;
    NVIC_SystemReset();
}

// ---- start-up and housekeeping
static void houseTask(void *arg) {  // lowest priority: if something keeps the processor to itself, the watchdog ends it
    (void)arg;
    for (;;) {
        WDOGn_Feed(WDOG0);
        halUs();
        radioHouse();
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void app_init(void) {  // from sl_main's start task, with the kernel running
    WDOG_Init_TypeDef w = WDOG_INIT_DEFAULT;
    CMU_ClockSelectSet(cmuClock_WDOG0, cmuSelect_ULFRCO);
#if defined(_CMU_CLKEN0_WDOG0_MASK)
    CMU_ClockEnable(cmuClock_WDOG0, true);
#endif
    w.perSel = wdogPeriod_16k;  // 16 s
#if defined(_WDOG_CFG_EM1RUN_MASK)
    w.em1Run = true;  // also while idle
#endif
    WDOGn_Init(WDOG0, &w);
    MSC_Init();
    sl_se_init();
    radioSystemInit();
    xTaskCreate(houseTask, "house", 1024 / sizeof(StackType_t), NULL, 1, NULL);
    apStart();
}

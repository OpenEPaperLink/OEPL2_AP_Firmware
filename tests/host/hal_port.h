// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#pragma once
// core/hal.h on a PC: the core as a Linux process, for tests (tests/host/hal_host.c).
#include <stdio.h>

#include "aes.h"
#include "rtos.h"

#define HAL_ISR
#define HAL_STACK(bytes) (bytes)
#define HAL_LOGI(tag, fmt, ...) fprintf(stderr, "I %s: " fmt "\n", tag, ##__VA_ARGS__)
#define HAL_LOGW(tag, fmt, ...) fprintf(stderr, "W %s: " fmt "\n", tag, ##__VA_ARGS__)
#define HAL_LOGE(tag, fmt, ...) fprintf(stderr, "E %s: " fmt "\n", tag, ##__VA_ARGS__)

#ifndef AP_CHIP
#define AP_CHIP 24  // looks like an EFR32MG24 to the coordinator
#endif
#define AP_CHIP_NAME "mg24"
#define AP_LINK_DESC "uart-host"
#ifndef AP_MAX_TAGS
#define AP_MAX_TAGS 256
#endif
#ifndef AP_MAX_CHUNKS
#define AP_MAX_CHUNKS 48
#endif
#define AP_HEAP_RESERVE (96 * 1024)
#define AP_RX_QUEUE 32
#define AP_LINK_PORTS 1
#define AP_OEPL1 1
#ifdef SMALL  // the tightest platform's limits (EFR32MG21)
#define AP_OEPL1_BLOCKS 1
#endif

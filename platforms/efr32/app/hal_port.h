// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#pragma once
// The EFR32 (series 2) side of core/hal.h: OS, AES, identity and limits. The board: boards/<board>.h
#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"

#include "aes.h"
#include "board.h"  // AP_CHIP, AP_CHIP_NAME, AP_LINK_DESC, AP_LINK_PORTS and the pins
#define AP_NEED_REPEAT_MS 300  // a 1 KB chunk takes 90 ms at 115200 baud, 22 ms at 460800; more behind a TCP bridge

#define HAL_ISR
// The core asks for what the ESP32 needs, where interrupts and the IDF use the task's stack too. Here half is plenty: the
// deepest path (engine: answer with a block) takes 1.4 KB without the SDK's part. FreeRTOS checks for overflows
#define HAL_STACK(bytes) ((bytes) / 2 / sizeof(StackType_t))
// There is no console: what the coordinator should know goes through linkLog(). The arguments are still checked
#define HAL_LOG_(tag, fmt, ...) do { if (0) printf("%s" fmt, tag, ##__VA_ARGS__); } while (0)
#define HAL_LOGI HAL_LOG_
#define HAL_LOGW HAL_LOG_
#define HAL_LOGE HAL_LOG_
#include <stdio.h>

#if AP_CHIP == 21  // 64 KB RAM
#define AP_MAX_TAGS 128
#define AP_MAX_CHUNKS 12
#define AP_HEAP_RESERVE (13 * 1024)  // task stacks and frame queue (~11 KB), and room for the OEPL1 block when needed
#define AP_RX_QUEUE 16
#define AP_OEPL1_BLOCKS 1
#define AP_ASSOC_SLOTS 2  // 2 x 800 bytes
#define AP_OEPL1_AT_BOOT 0  // the 4 KB OEPL1 block only when an offer comes: with it taken at boot (and the tables at their
                            // minimum size) too little heap was left for the link, and a new image never got a session
#define OTA_TRIAL_S 300   // the link runs through a gateway (TCP): the coordinator can take minutes to be back
#define AP_JOIN_SLOTS 4   // 4 x 136 bytes
#else  // 256 KB RAM
#define AP_MAX_TAGS 1024
#define AP_MAX_CHUNKS 96
#define AP_HEAP_RESERVE (40 * 1024)
#define AP_RX_QUEUE 32
#endif
#ifndef AP_OEPL1
#define AP_OEPL1 1
#endif

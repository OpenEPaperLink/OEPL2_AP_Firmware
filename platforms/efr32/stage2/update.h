// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#pragma once
// The update state machine (stage2/update.c), apart from the hardware so tests/test_update.py can cut its power.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "layout.h"

typedef enum { UP_BOOT, UP_BOOT_TRIAL, UP_BROKEN } UpResult;
UpResult upRun(void);  // at every start, before EXEC: do what the STATE page asks for

// provided by the platform; false = the flash refused
const uint8_t *flAt(uint32_t addr);
bool flErase(uint32_t page);
bool flWrite(uint32_t addr, const void *data, size_t n);  // n a multiple of 4
void sha256(const uint8_t *m, size_t n, uint8_t out[32]);

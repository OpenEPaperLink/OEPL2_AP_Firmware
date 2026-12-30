// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#pragma once
// AES-128 encryption in software, for platforms without a fast enough AES block: a hal_port.h includes this to get
// HalAes and its three functions. One 1 KB table; about 12 us per block on a Cortex-M33 at 80 MHz.
#include <stdint.h>

typedef struct {
    uint32_t rk[44];
} HalAes;
void halAesInit(HalAes *c, const uint8_t key[16]);
void halAesEnc(HalAes *c, const uint8_t in[16], uint8_t out[16]);
static inline void halAesFree(HalAes *c) { (void)c; }

// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#pragma once
// The flash functions of Silicon Labs' emlib that the EFR32 platform uses, for tests/host/hal_host.c
#include <stdint.h>
typedef int MSC_Status_TypeDef;
#define mscReturnOk 0
MSC_Status_TypeDef MSC_ErasePage(uint32_t *startAddress);
MSC_Status_TypeDef MSC_WriteWord(uint32_t *address, void const *data, uint32_t numBytes);

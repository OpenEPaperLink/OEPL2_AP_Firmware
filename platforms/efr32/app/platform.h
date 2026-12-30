// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#pragma once
// Between the files of the EFR32 platform
void radioSystemInit(void);  // RAIL up, so halUs() works; the radio itself starts in halRadioInit()
void radioHouse(void);       // every second: calibration, and is the receiver still on

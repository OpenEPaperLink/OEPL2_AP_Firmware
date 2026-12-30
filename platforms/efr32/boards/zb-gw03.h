// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#pragma once
// Sonoff/eWeLink ZB-GW03: the EFR32MG21 module (SM-011) behind the gateway's ESP32. ESPHome's uart_tcp turns the UART
// into a TCP port. PA00 is the bootloader's download mode pin, not used here.
#define AP_CHIP 21
#define AP_CHIP_NAME "mg21"
#define AP_LINK_DESC "uart0-b1-b0-460800-gw03"
#define AP_LINK_PORTS 1
#define BOARD_UARTS {.usart = USART0, .tx = {gpioPortB, 1}, .rx = {gpioPortB, 0}},
#define BOARD_BAUD 460800  // as in the gateway's ESPHome configuration; the bootloader has the same (build.py)

// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#pragma once
// Seeed XIAO MG24 (Sense). Two link ports: the USB-C connector (through the board's USB-serial chip) and a UART on
// the header, D6 = TX, D7 = RX.
#define AP_CHIP 24
#define AP_CHIP_NAME "mg24"
#ifdef BOARD_ANTENNA_EXTERNAL  // U.FL connector instead of the ceramic antenna
#define AP_LINK_DESC "uart1-c6-c7-115200-xiao-ufl"
#else
#define AP_LINK_DESC "uart1-c6-c7-115200-xiao"
#endif
#define AP_LINK_PORTS 2
#define BOARD_UARTS                                                                   \
    {.usart = USART0, .tx = {gpioPortA, 8}, .rx = {gpioPortA, 9}}, \
    {.eusart = EUSART1, .tx = {gpioPortC, 6}, .rx = {gpioPortC, 7}},
#define BOARD_BAUD 115200
// RF switch: PB5 powers it, PB4 high selects the U.FL connector
#define BOARD_RF_SWITCH 1

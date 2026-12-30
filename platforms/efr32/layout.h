// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#pragma once
// Flash layout, shared by stage2, the application and tools/image.py (which reads the numbers from here).
//
//   FLASH start  Gecko bootloader      Silicon Labs' own, XMODEM over the UART: first install and recovery
//   STAGE2       8 KB                  installs updates and rolls them back (stage2/); boots EXEC
//   EXEC         SLOT_SIZE             the running application
//   NEW          SLOT_SIZE             the update as received over the link: ImgHeader + application
//   OLD          SLOT_SIZE             the application before the update, for the rollback
//   STATE        8 KB                  UpState: how far the update is
//   CFG_A, CFG_B 8 KB each             settings (name, link key), written in turn
//
// An update over the link replaces EXEC only. So this layout is fixed for devices in the field: changing it needs a
// new install through the bootloader.
#include <stdint.h>

#define PAGE_SIZE 0x2000u
#if AP_CHIP == 21
#define FLASH_START 0x00000000u
#define FLASH_BYTES 0x000C0000u  // 768 KB
#define STAGE2_ADDR 0x00004000u  // after the 16 KB bootloader
#define SLOT_SIZE 0x0003C000u    // 240 KB
#define RAM_BYTES 0x00010000u    // 64 KB
#elif AP_CHIP == 24
#define FLASH_START 0x08000000u
#define FLASH_BYTES 0x00180000u  // 1536 KB
#define STAGE2_ADDR 0x08006000u  // after the 24 KB bootloader
#define SLOT_SIZE 0x00070000u    // 448 KB
#define RAM_BYTES 0x00040000u    // 256 KB
#endif
#define EXEC_ADDR (STAGE2_ADDR + PAGE_SIZE)
#define NEW_ADDR (EXEC_ADDR + SLOT_SIZE)
#define OLD_ADDR (NEW_ADDR + SLOT_SIZE)
#define STATE_ADDR (FLASH_START + FLASH_BYTES - 3 * PAGE_SIZE)
#define CFG_A_ADDR (FLASH_START + FLASH_BYTES - 2 * PAGE_SIZE)
#define CFG_B_ADDR (FLASH_START + FLASH_BYTES - 1 * PAGE_SIZE)
#define RAM_ADDR 0x20000000u
_Static_assert(OLD_ADDR + SLOT_SIZE <= STATE_ADDR, "flash layout");

// The first 64 bytes of an update file (little endian), followed by the application, linked for EXEC_ADDR
#define IMG_MAGIC "OEPL2EFR"
typedef struct {
    char magic[8];
    uint16_t headerSize;  // 64
    uint16_t chip;        // 21, 24
    uint32_t loadAddr;    // EXEC_ADDR
    uint32_t size;        // of the application, a multiple of 4
    uint8_t sha256[32];   // of the application
    uint8_t reserved[12];
} ImgHeader;
_Static_assert(sizeof(ImgHeader) == 64, "ImgHeader");

// STATE page. The application writes magic..req, stage2 the rest, "confirmed" the application again. Every flag is
// one flash word that goes from erased to written once, after the work it stands for is complete. A flag counts as
// set as soon as it is not erased anymore: power may be lost while it is written, but the work was done
#define UP_MAGIC 0x32455055u  // "UPE2"
typedef struct {
    uint32_t magic;
    uint32_t size;
    uint8_t sha256[32];
    uint32_t req;        // install NEW
    uint32_t saved;      // EXEC copied to OLD
    uint32_t installed;  // NEW copied to EXEC
    uint32_t booted;     // the new application was started once, on trial
    uint32_t confirmed;  // it had a coordinator session: keep it
    uint32_t rolledBack; // it had not: OLD is back in EXEC. Or NEW was no good and nothing changed
} UpState;
#define UP_ERASED 0xFFFFFFFFu
#define UP_DONE 0u

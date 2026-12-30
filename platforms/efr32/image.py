#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
# Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
"""The EFR32 firmware files (layout.h): the update image, the Gecko bootloader's GBL, Intel HEX."""
import hashlib, os, re, struct, subprocess, zlib

HERE = os.path.dirname(os.path.abspath(__file__))


def layout(chip, cc="gcc"):
    """The numbers of layout.h, by letting the preprocessor work them out."""
    names = "FLASH_START FLASH_BYTES STAGE2_ADDR SLOT_SIZE EXEC_ADDR NEW_ADDR OLD_ADDR STATE_ADDR CFG_A_ADDR CFG_B_ADDR PAGE_SIZE RAM_ADDR RAM_BYTES".split()
    src = '#include "layout.h"\n' + "".join("@%s %s\n" % (n, n) for n in names).replace("@", "@@")
    src = '#include "layout.h"\n' + "".join('@@"%s" %s\n' % (n, n) for n in names)
    t = subprocess.run([cc, "-E", "-P", "-DAP_CHIP=%d" % chip, "-I" + HERE, "-"], input=src, capture_output=True, text=True, check=True).stdout
    return {n: eval(re.sub(r"(?<=[0-9A-Fa-f])u\b", "", e)) for n, e in re.findall(r'@@\s*"(\w+)" (.*)', t)}


def update(app, chip, load):
    """The file for an update over the coordinator link: 64 byte header + application."""
    app += b"\xff" * (-len(app) % 4)
    return struct.pack("<8sHHII32s12x", b"OEPL2EFR", 64, chip, load, len(app), hashlib.sha256(app).digest()) + app


def gbl(parts):
    """GBL version 3, unsigned: [(address, data)]. The bootloader erases the pages it writes to."""
    tag = lambda t, d: struct.pack("<II", t, len(d)) + d
    b = tag(0x03A617EB, struct.pack("<II", 0x03000000, 0))
    b += tag(0xF40A0AF4, struct.pack("<III16s", 1 << 5, 1, 0, b"OEPL2-AP\0\0\0\0\0\0\0\0"))
    for a, d in parts:
        b += tag(0xFD0303FD, struct.pack("<I", a) + d + b"\xff" * (-len(d) % 4))
    b += struct.pack("<II", 0xFC0404FC, 4)
    return b + struct.pack("<I", zlib.crc32(b))


def ihex(parts):
    rec = lambda a, t, d: ":" + (lambda r: (r + bytes([-sum(r) & 255])).hex().upper())(bytes([len(d), a >> 8 & 255, a & 255, t]) + d) + "\n"
    out, hi = "", None
    for a, d in parts:
        for o in range(0, len(d), 16):
            if (a + o) >> 16 != hi:
                hi = (a + o) >> 16; out += rec(0, 4, struct.pack(">H", hi))
            out += rec((a + o) & 0xFFFF, 0, d[o:o + 16])
    return out + rec(0, 1, b"")

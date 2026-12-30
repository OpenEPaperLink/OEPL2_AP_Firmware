#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
# Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
"""platforms/efr32/stage2/update.c on simulated flash, losing power during every single flash operation.
Needs: gcc. Run: python3 tests/test_update.py"""
import ctypes, hashlib, os, random, struct, subprocess, tempfile, unittest

HERE = os.path.dirname(os.path.abspath(__file__))
EFR = os.path.join(HERE, "..", "platforms", "efr32")
CORE = os.path.join(HERE, "..", "core")
_dir = tempfile.TemporaryDirectory()
SIM = os.path.join(_dir.name, "sim.c")
open(SIM, "w").write(r'''
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include "update.h"
uint8_t fl[FLASH_BYTES]; int ops, cutAt, stuck; static jmp_buf jb;
static uint8_t *P(uint32_t a, size_t n) { if (a - FLASH_START > FLASH_BYTES || a - FLASH_START + n > FLASH_BYTES) abort(); return fl + (a - FLASH_START); }
const uint8_t *flAt(uint32_t a) { return P(a, 1); }
static void prot(uint32_t a, size_t n) { if (a < EXEC_ADDR || a + n > CFG_A_ADDR) abort(); }  /* never bootloader, stage2, settings */
/* a cut leaves the operation half done, with noise in the word or page it was busy with */
bool flErase(uint32_t a) {
    prot(a, PAGE_SIZE); if (a % PAGE_SIZE) abort();
    uint8_t *p = P(a, PAGE_SIZE);
    if (++ops == cutAt) { for (unsigned i = 0; i < PAGE_SIZE; i++) p[i] |= rand(); longjmp(jb, 1); }
    memset(p, 0xFF, PAGE_SIZE); return true;
}
bool flWrite(uint32_t a, const void *d, size_t n) {
    const uint8_t *s = d; prot(a, n); if ((a | n) & 3) abort();
    uint8_t *p = P(a, n);
    int cut = ++ops == cutAt; size_t m = cut ? rand() % (n / 4) * 4 : n;
    for (size_t i = 0; i < m; i++) { if (p[i] != 0xFF) abort(); p[i] = s[i]; }
    if (cut) { for (int i = 0; i < 4; i++) p[m + i] &= s[m + i] | rand(); longjmp(jb, 1); }
    return true;
}
int run(int cut) { ops = 0; cutAt = cut; if (setjmp(jb)) return -1; return upRun(); }
uint32_t lay(int i) { uint32_t v[] = {FLASH_START, EXEC_ADDR, NEW_ADDR, OLD_ADDR, STATE_ADDR, SLOT_SIZE, FLASH_BYTES}; return v[i]; }
''')


def build(chip):
    so = os.path.join(_dir.name, "sim%d.so" % chip)
    subprocess.run(["gcc", "-shared", "-fPIC", "-O2", "-Wall", "-Wextra", "-DAP_CHIP=%d" % chip, "-I" + EFR,
                    "-I" + EFR + "/stage2", "-I" + CORE, "-I" + HERE + "/host", SIM, EFR + "/stage2/update.c", CORE + "/claimcrypto.c", "-o", so],
                   check=True)
    return ctypes.CDLL(so)


BOOT, TRIAL, BROKEN = 0, 1, 2


class Update(unittest.TestCase):
    chip = 21

    @classmethod
    def setUpClass(cls):
        cls.L = build(cls.chip)
        cls.L.lay.restype = ctypes.c_uint32
        cls.base, cls.EXEC, cls.NEW, cls.OLD, cls.STATE, cls.SLOT, cls.size = (cls.L.lay(i) for i in range(7))
        cls.fl = (ctypes.c_uint8 * cls.size).in_dll(cls.L, "fl")
        cls.old, cls.new = random.randbytes(30001), random.randbytes(40000)  # small, so all cuts can be tried

    def put(self, a, d):
        self.fl[a - self.base:a - self.base + len(d)] = d

    def get(self, a, n):
        return bytes(self.fl[a - self.base:a - self.base + n])

    def flags(self):
        return [w != 0xFFFFFFFF for w in struct.unpack("<6I", self.get(self.STATE + 40, 24))]

    def stage(self, new=None, sha=None):
        """What the application leaves behind after receiving an update (halOtaEnd)."""
        ctypes.memset(self.fl, 0xFF, self.size)
        new = self.new if new is None else new
        sha = sha or hashlib.sha256(new).digest()
        self.put(self.EXEC, self.old)
        self.put(self.OLD, random.randbytes(self.SLOT))  # leftovers
        self.put(self.NEW, struct.pack("<8sHHII32s12x", b"OEPL2EFR", 64, self.chip, self.EXEC, len(new), sha) + new)
        self.put(self.STATE, struct.pack("<II32sI", 0x32455055, len(new), sha, 0))

    def running(self):
        for name, img in (("old", self.old), ("new", self.new)):
            if self.get(self.EXEC, len(img)) == img:
                return name
        return "garbage"

    def test_good_and_bad_update(self):
        self.stage()
        self.assertEqual((self.L.run(0), self.running()), (TRIAL, "new"))
        self.put(self.STATE + 56, bytes(4))  # confirmed
        for _ in range(3):
            self.assertEqual((self.L.run(0), self.running()), (BOOT, "new"))
        self.stage()  # crashes, or gets no session
        self.assertEqual((self.L.run(0), self.running()), (TRIAL, "new"))
        for _ in range(3):
            self.assertEqual((self.L.run(0), self.running()), (BOOT, "old"))

    def test_damaged(self):
        self.stage(sha=bytes(32)); self.assertEqual((self.L.run(0), self.running()), (BOOT, "old"))
        self.stage(); self.put(self.NEW + 5000, b"\0\0\0\0\1"); self.assertEqual((self.L.run(0), self.running()), (BOOT, "old"))
        self.stage(); self.put(self.NEW + 10, b"\x63"); self.assertEqual((self.L.run(0), self.running()), (BOOT, "old"))
        for garbage in (b"\0" * 8192, random.randbytes(8192)):  # e.g. what the Zigbee firmware left there
            self.stage(); self.put(self.STATE, garbage); self.assertEqual((self.L.run(0), self.running()), (BOOT, "old"))

    def power_loss(self, part, parts=4):
        """Cut every operation of the installation, and of the rollback; then once more during the recovery."""
        self.stage(); self.L.run(0); n = ctypes.c_int.in_dll(self.L, "ops").value
        self.L.run(0); back = ctypes.c_int.in_dll(self.L, "ops").value
        self.assertGreater(n, 40); self.assertGreater(back, 5)
        seen = set()
        for cut in range(1 + part, n + 1, parts):
            self.stage(); self.assertEqual(self.L.run(cut), -1)
            for again in random.sample(range(1, n), 2):
                if self.L.run(again) != -1:
                    break
            r = self.L.run(0) if not self.flags()[3] else TRIAL
            if r == TRIAL and self.running() == "new" and not self.flags()[5]:
                seen.add("installed")
            r = self.L.run(0)  # not confirmed: ends with the old one, always
            self.assertEqual((r, self.running(), self.flags()[5]), (BOOT, "old", True), "cut %d" % cut)
        self.assertIn("installed", seen)
        for cut in range(1 + part, back + 1, parts):
            self.stage(); self.L.run(0); self.assertEqual(self.L.run(cut), -1)
            self.assertEqual((self.L.run(0), self.running()), (BOOT, "old"), "rollback cut %d" % cut)

    def test_power_loss_1(self):
        self.power_loss(0)

    def test_power_loss_2(self):
        self.power_loss(1)

    def test_power_loss_3(self):
        self.power_loss(2)

    def test_power_loss_4(self):
        self.power_loss(3)


class UpdateMG24(Update):
    chip = 24


if __name__ == "__main__":
    unittest.main()

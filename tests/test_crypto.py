#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
# Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
"""core/aes.c, crypto.c and claimcrypto.c against published vectors and Python's cryptography package.
Needs: gcc, pip install cryptography. Run: python3 tests/test_crypto.py"""
import ctypes, hashlib, os, subprocess, tempfile, unittest
from cryptography.exceptions import InvalidTag
from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from cryptography.hazmat.primitives.ciphers.aead import AESCCM
from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat

HERE = os.path.dirname(os.path.abspath(__file__))
CORE = os.path.join(HERE, "..", "core")
_dir = tempfile.TemporaryDirectory()
SO = os.path.join(_dir.name, "crypto.so")
subprocess.run(["gcc", "-shared", "-fPIC", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror", "-fsanitize=undefined",
                "-fno-sanitize-recover", "-I" + CORE, "-I" + os.path.join(HERE, "host"), "-o", SO,
                *(os.path.join(CORE, f) for f in ("aes.c", "crypto.c", "claimcrypto.c"))], check=True)
L = ctypes.CDLL(SO)
L.ccmOpen.restype = ctypes.c_bool
Z = ctypes.c_size_t


def buf(n):
    return ctypes.create_string_buffer(n)


def ecb(k, m):
    o = buf(16); L.aesEcb(k, m, o); return o.raw


def x25519(k, p):
    o = buf(32); L.x25519(o, k, p); return o.raw


def sha(m):
    o = buf(32); L.sha256(m, Z(len(m)), o); return o.raw


class Crypto(unittest.TestCase):
    def test_aes(self):
        self.assertEqual(ecb(bytes(range(16)), bytes.fromhex("00112233445566778899aabbccddeeff")).hex(),
                         "69c4e0d86a7b0430d8cdb78070b4c55a")  # FIPS-197 C.1
        for _ in range(300):
            k, m = os.urandom(16), os.urandom(16)
            self.assertEqual(ecb(k, m), Cipher(algorithms.AES(k), modes.ECB()).encryptor().update(m))

    def test_ccm(self):
        for n in list(range(0, 40)) + [84, 91, 1030]:
            for al in (0, 5, 26):
                k, no, aad, m = os.urandom(16), os.urandom(13), os.urandom(al), os.urandom(n)
                o = buf(n + 8); L.ccmSeal(k, no, aad, Z(al), m, Z(n), o)
                self.assertEqual(o.raw, AESCCM(k, tag_length=8).encrypt(no, m, aad))
                back = buf(n + 1)
                self.assertTrue(L.ccmOpen(k, no, aad, Z(al), o.raw, Z(n), back)); self.assertEqual(back.raw[:n], m)
                bad = bytearray(o.raw); bad[-1] ^= 1
                self.assertFalse(L.ccmOpen(k, no, aad, Z(al), bytes(bad), Z(n), back))

    def test_sha256(self):
        for n in list(range(0, 130)) + [1000]:
            m = os.urandom(n); self.assertEqual(sha(m), hashlib.sha256(m).digest(), n)

    def test_x25519(self):
        h = bytes.fromhex  # RFC 7748 5.2 and 6.1
        self.assertEqual(x25519(h("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4"),
                                h("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c")).hex(),
                         "c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552")
        self.assertEqual(x25519(h("4b66e9d4d1b4673c5ad22691957d6af5c11b6421e0ea01d42ca4169e7918ba0d"),
                                h("e5210f12786811d3f4b7959d0538ae2c31dbe7106fc03c3efc4cd549c715a493")).hex(),
                         "95cbde9476e8907d7aade45cb4b873f88b595a68799fa152e6f8f7647aac7957")
        for _ in range(100):
            a, b = X25519PrivateKey.generate(), X25519PrivateKey.generate()
            raw, bp = a.private_bytes_raw(), b.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)
            self.assertEqual(x25519(raw, None), a.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw))
            self.assertEqual(x25519(raw, bp), a.exchange(b.public_key()))
        for low in (bytes(32), b"\x01" + bytes(31)):  # small order: all zero, refused by the caller
            self.assertEqual(x25519(os.urandom(32), low), bytes(32))
        k = u = b"\x09" + bytes(31)  # RFC 7748 5.2, iterated 1000 times
        for _ in range(1000):
            k, u = x25519(k, u), k
        self.assertEqual(k.hex(), "684cf59ba83309552800ef566f2f4d3c1c3887c49360e3875f2eb94d99532c51")


if __name__ == "__main__":
    unittest.main()

// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MIC_LEN 8

void aesEcb(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);
// AES-128-CCM, M = 8, L = 2, 13-byte nonce. out = ciphertext | MIC (out may equal in)
void ccmSeal(const uint8_t key[16], const uint8_t nonce[13], const uint8_t *aad, size_t alen, const uint8_t *in, size_t len,
             uint8_t *out);
// in = ciphertext | MIC; len = ciphertext length. out may equal in
bool ccmOpen(const uint8_t key[16], const uint8_t nonce[13], const uint8_t *aad, size_t alen, const uint8_t *in, size_t len,
             uint8_t *out);
// plain CBC-MAC (zero IV, zero-padded last block); only for fixed-length or length-prefixed inputs
void cbcMac(const uint8_t key[16], const uint8_t *msg, size_t len, uint8_t out[16]);

void sha256(const uint8_t *d, size_t n, uint8_t out[32]);
// X25519 (RFC 7748): out = scalar * point; point NULL = the base point (scalar -> public key)
void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t *point);

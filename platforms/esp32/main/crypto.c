// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
// AES on the C6's hardware engine (mbedtls 4 dropped the classic API; esp_aes is the port layer underneath).
#include "crypto.h"

#include <string.h>

#include "aes/esp_aes.h"

void aesEcb(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
    esp_aes_context c;
    esp_aes_init(&c);
    esp_aes_setkey(&c, key, 128);
    esp_aes_crypt_ecb(&c, ESP_AES_ENCRYPT, in, out);
    esp_aes_free(&c);
}

static void cbcRun(esp_aes_context *c, uint8_t x[16], const uint8_t *p, size_t n, int *fill) {
    while (n--) {
        x[(*fill)++] ^= *p++;
        if (*fill == 16) {
            esp_aes_crypt_ecb(c, ESP_AES_ENCRYPT, x, x);
            *fill = 0;
        }
    }
}

static void cbcPad(esp_aes_context *c, uint8_t x[16], int *fill) {
    if (*fill) {
        esp_aes_crypt_ecb(c, ESP_AES_ENCRYPT, x, x);
        *fill = 0;
    }
}

static void ccmMac(esp_aes_context *c, const uint8_t nonce[13], const uint8_t *aad, size_t alen, const uint8_t *msg,
                   size_t len, uint8_t x[16]) {
    int fill = 0;
    x[0] = (alen ? 0x40 : 0) | (((MIC_LEN - 2) / 2) << 3) | 1;
    memcpy(x + 1, nonce, 13);
    x[14] = len >> 8;
    x[15] = len;
    esp_aes_crypt_ecb(c, ESP_AES_ENCRYPT, x, x);
    if (alen) {
        x[0] ^= alen >> 8;
        x[1] ^= alen;
        fill = 2;
        cbcRun(c, x, aad, alen, &fill);
        cbcPad(c, x, &fill);
    }
    cbcRun(c, x, msg, len, &fill);
    cbcPad(c, x, &fill);
}

static void ctrBlock(esp_aes_context *c, const uint8_t nonce[13], uint16_t i, uint8_t s[16]) {
    uint8_t a[16];
    a[0] = 1;
    memcpy(a + 1, nonce, 13);
    a[14] = i >> 8;
    a[15] = i;
    esp_aes_crypt_ecb(c, ESP_AES_ENCRYPT, a, s);
}

static void ctrCrypt(esp_aes_context *c, const uint8_t nonce[13], const uint8_t *in, size_t len, uint8_t *out) {
    uint8_t s[16];
    for (size_t o = 0, i = 1; o < len; o += 16, i++) {
        ctrBlock(c, nonce, i, s);
        for (size_t j = 0; j < 16 && o + j < len; j++) out[o + j] = in[o + j] ^ s[j];
    }
}

void ccmSeal(const uint8_t key[16], const uint8_t nonce[13], const uint8_t *aad, size_t alen, const uint8_t *in, size_t len,
             uint8_t *out) {
    esp_aes_context c;
    uint8_t x[16], s[16];
    esp_aes_init(&c);
    esp_aes_setkey(&c, key, 128);
    ccmMac(&c, nonce, aad, alen, in, len, x);
    ctrCrypt(&c, nonce, in, len, out);
    ctrBlock(&c, nonce, 0, s);
    for (int j = 0; j < MIC_LEN; j++) out[len + j] = x[j] ^ s[j];
    esp_aes_free(&c);
}

bool ccmOpen(const uint8_t key[16], const uint8_t nonce[13], const uint8_t *aad, size_t alen, const uint8_t *in, size_t len,
             uint8_t *out) {
    esp_aes_context c;
    uint8_t x[16], s[16], mic[MIC_LEN], diff = 0;
    memcpy(mic, in + len, MIC_LEN);
    esp_aes_init(&c);
    esp_aes_setkey(&c, key, 128);
    ctrCrypt(&c, nonce, in, len, out);
    ccmMac(&c, nonce, aad, alen, out, len, x);
    ctrBlock(&c, nonce, 0, s);
    for (int j = 0; j < MIC_LEN; j++) diff |= mic[j] ^ x[j] ^ s[j];
    esp_aes_free(&c);
    return diff == 0;
}

void cbcMac(const uint8_t key[16], const uint8_t *msg, size_t len, uint8_t out[16]) {
    esp_aes_context c;
    int fill = 0;
    memset(out, 0, 16);
    esp_aes_init(&c);
    esp_aes_setkey(&c, key, 128);
    cbcRun(&c, out, msg, len, &fill);
    cbcPad(&c, out, &fill);
    esp_aes_free(&c);
}

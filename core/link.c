// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
// Coordinator link: SLIP framing, PSK secure channel, provisioning and claiming (OEPL2_Protocol spec/12). The bytes
// come from and go to the platform's ports (halLinkPorts).
// No Wi-Fi: a C6 sharing its radio between Wi-Fi and 802.15.4 measured badly (docs/measurements.md); TCP belongs on a bridge.
#include <stdio.h>
#include <string.h>

#include "ap.h"
#include "crypto.h"

static const char *TAG = "link";

#define SLIP_END 0xC0
#define SLIP_ESC 0xDB
#define SLIP_ESC_END 0xDC
#define SLIP_ESC_ESC 0xDD
#define FRAME_MAX 1400

#define CLAIM_WINDOW_S 600  // after power-on: how long an AP without a PSK can be claimed

static ApCfg cfg;

// A claimed PSK that no session has confirmed yet (RAM only)
static struct {
    bool have, hasName;
    uint8_t id;  // counts claims: a session opened with an older pending PSK must not commit the newer one
    uint8_t psk[16];
    char name[33];
} pend;

// ---- channels ----------------------------------------------------------------------------------------------------
typedef struct {
    const HalLinkPort *port;
    uint8_t buf[FRAME_MAX];
    size_t len;
    bool esc, ovf;
    int state;  // 0 idle, 1 keys derived (waiting for SESSION), 2 established
    bool claimed;     // the keys come from the pending PSK pend.id == claimId: SESSION commits it
    uint8_t claimId;
    uint8_t kc2a[16], ka2c[16];
    uint32_t rxCtr, txCtr;
    bool rxAny;
} Chan;

static Chan chans[AP_LINK_PORTS];
static Chan *active;
// One frame at a time over all ports: handleFrame's buffers (msg, the claim's m, x25519's state) are static, and
// with two ports two reader tasks would decrypt into them at once
#if AP_LINK_PORTS > 1
static SemaphoreHandle_t rxLock;
#endif
static SemaphoreHandle_t sendLock;

static uint16_t crc16(const uint8_t *d, size_t n) {
    uint16_t c = 0xFFFF;
    while (n--) {
        c ^= (uint16_t)(*d++) << 8;
        for (int i = 0; i < 8; i++) c = (c & 0x8000) ? (c << 1) ^ 0x1021 : c << 1;
    }
    return c;
}

// SLIP-encode cmd|a|b|crc and write it (caller holds sendLock)
static void frameWrite(Chan *c, uint8_t cmd, const uint8_t *a, size_t alen, const uint8_t *b, size_t blen) {
    static uint8_t out[2 * FRAME_MAX + 8];
    size_t o = 0;
    uint16_t crc = 0xFFFF;
    const uint8_t *parts[3] = {&cmd, a, b};
    size_t lens[3] = {1, alen, blen};
    uint8_t tail[2];
    out[o++] = SLIP_END;
#define PUT(x)                                                                         \
    do {                                                                               \
        uint8_t _v = (x);                                                              \
        if (_v == SLIP_END) { out[o++] = SLIP_ESC; out[o++] = SLIP_ESC_END; }          \
        else if (_v == SLIP_ESC) { out[o++] = SLIP_ESC; out[o++] = SLIP_ESC_ESC; }     \
        else out[o++] = _v;                                                            \
    } while (0)
    for (int k = 0; k < 3; k++)
        for (size_t i = 0; i < lens[k]; i++) {
            uint8_t v = parts[k][i];
            PUT(v);
            crc ^= (uint16_t)v << 8;
            for (int j = 0; j < 8; j++) crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1;
        }
    tail[0] = crc;
    tail[1] = crc >> 8;
    PUT(tail[0]);
    PUT(tail[1]);
    out[o++] = SLIP_END;
#undef PUT
    c->port->write(out, o);
}

static void plainSend(Chan *c, uint8_t cmd, const void *p, size_t n) {
    xSemaphoreTake(sendLock, portMAX_DELAY);
    frameWrite(c, cmd, p, n, NULL, 0);
    xSemaphoreGive(sendLock);
}

static void sealedSend(Chan *c, const uint8_t *msg, size_t n) {
    static uint8_t rec[FRAME_MAX];
    uint8_t nonce[13] = {2};
    if (n + 4 + MIC_LEN > sizeof(rec)) return;
    wr32(rec, c->txCtr);
    memcpy(nonce + 1, rec, 4);
    uint8_t aad[5] = {L_SEALED, rec[0], rec[1], rec[2], rec[3]};
    ccmSeal(c->ka2c, nonce, aad, 5, msg, n, rec + 4);
    c->txCtr++;
    frameWrite(c, L_SEALED, rec, 4 + n + MIC_LEN, NULL, 0);
}

static volatile int64_t lastRecordUs;  // last authenticated record from the coordinator

bool linkUp(void) { return active && active->state == 2; }

// Serve tags only while a coordinator is demonstrably alive: it pings every 5 s. Without one (it went down, or this AP
// was powered up on its own) the AP stays silent, so tags move to an AP that is managed.
bool linkFresh(void) { return linkUp() && halUs() - lastRecordUs < (int64_t)LINK_FRESH_S * 1000000; }

bool linkSend(uint8_t type, const void *a, size_t alen, const void *b, size_t blen) {
    static uint8_t msg[FRAME_MAX];
    bool ok = false;
    if (1 + alen + blen > sizeof(msg) - 16) return false;
    xSemaphoreTake(sendLock, portMAX_DELAY);
    if (active && active->state == 2) {
        msg[0] = type;
        if (alen) memcpy(msg + 1, a, alen);
        if (blen) memcpy(msg + 1 + alen, b, blen);
        sealedSend(active, msg, 1 + alen + blen);
        ok = true;
    }
    xSemaphoreGive(sendLock);
    return ok;
}

void linkLog(const char *fmt, ...) {
    char s[160];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s, sizeof(s), fmt, ap);
    va_end(ap);
    HAL_LOGI(TAG, "%s", s);
    if (n > 0) linkSend(E_LOG, s, (size_t)n < sizeof(s) ? (size_t)n : sizeof(s) - 1, NULL, 0);
}

static void deriveKeys(Chan *c, const uint8_t *psk, const uint8_t *nc, const uint8_t *ns) {
    uint8_t m[48];
    memcpy(m, "OEPL2-LINK-C2A\0\0", 16);
    memcpy(m + 16, nc, 16);
    memcpy(m + 32, ns, 16);
    cbcMac(psk, m, 48, c->kc2a);
    memcpy(m, "OEPL2-LINK-A2C\0\0", 16);
    cbcMac(psk, m, 48, c->ka2c);
}

// ---- provisioning ------------------------------------------------------------------------------------------------
// The value of TLV type t in p, or NULL
static const uint8_t *cfgTlv(const uint8_t *p, size_t n, uint8_t t, uint8_t *len) {
    for (size_t o = 0; o + 2 <= n && o + 2 + p[o + 1] <= n; o += 2 + p[o + 1])
        if (p[o] == t) {
            *len = p[o + 1];
            return p + o + 2;
        }
    return NULL;
}

static bool cfgName(const uint8_t *p, size_t n, char name[33]) {
    uint8_t l;
    const uint8_t *v = cfgTlv(p, n, 4, &l);
    if (!v || l > 32) return false;
    memcpy(name, v, l);
    name[l] = 0;
    return true;
}

static void handleConfigSet(Chan *c, const uint8_t *p, size_t n) {
    uint8_t r[9], l;
    const uint8_t *v = cfgTlv(p, n, 3, &l);
    if (v && l == 16) {
        memcpy(cfg.psk, v, 16);
        cfg.hasPsk = true;
        pend.have = false;
    }
    cfgName(p, n, cfg.name);
    memcpy(r, g_apMac, 8);
    r[8] = halCfgSave(&cfg) ? 0 : 1;
    plainSend(c, L_CONFIG_OK, r, 9);
}

static bool claimWindow(void) { return halUs() < (int64_t)CLAIM_WINDOW_S * 1000000; }

static void handleConfigGet(Chan *c) {
    uint8_t r[8 + 1 + 1 + 4 + 2 + 1];
    memset(r, 0, sizeof(r));
    memcpy(r, g_apMac, 8);
    r[8] = cfg.hasPsk;
    r[9] = !cfg.hasPsk && claimWindow();  // claimable
    // r[10..13] stay 0 (an IP address once)
    wr16(r + 14, AP_FW_VERSION);
    r[16] = AP_CHIP;
    plainSend(c, L_CONFIG_INFO, r, sizeof(r));
}

// CLAIM: coordPub(32) [TLVs]. Sets the PSK over any link by X25519, but only while this AP has none and shortly after
// power-on. It stays pending until a session opened with it proves that the coordinator has it too.
static void handleClaim(Chan *c, const uint8_t *p, size_t n) {
    uint8_t r[8 + 1 + 32], priv[32], shared[32], h[32], z = 0;
    static uint8_t m[11 + 32 + 8 + 32 + 32];  // "OEPL2-CLAIM" shared apMac coordPub apPub
    if (n < 32) return;
    memcpy(r, g_apMac, 8);
    r[8] = cfg.hasPsk ? 1 : !claimWindow() ? 2 : 0;
    if (!r[8]) {
        halRandomBytes(priv, 32);
        x25519(r + 9, priv, NULL);
        x25519(shared, priv, p);
        for (int i = 0; i < 32; i++) z |= shared[i];
        if (!z) r[8] = 3;  // a public key of small order: anyone could compute the PSK
    }
    if (!r[8]) {
        memcpy(m, "OEPL2-CLAIM", 11);
        memcpy(m + 11, shared, 32);
        memcpy(m + 43, g_apMac, 8);
        memcpy(m + 51, p, 32);
        memcpy(m + 83, r + 9, 32);
        sha256(m, sizeof(m), h);
        memcpy(pend.psk, h, 16);
        pend.hasName = cfgName(p + 32, n - 32, pend.name);
        pend.id++;
        pend.have = true;
    }
    memset(priv, 0, sizeof(priv));
    memset(shared, 0, sizeof(shared));
    memset(h, 0, sizeof(h));
    memset(m, 0, sizeof(m));
    HAL_LOGI(TAG, "claim on %s: status %u", c->port->name, r[8]);
    plainSend(c, L_CLAIM_OK, r, r[8] ? 9 : 41);
}

// a session under the pending PSK: the coordinator has it, so keep it
static bool claimCommit(const Chan *c) {
    if (cfg.hasPsk || !pend.have || pend.id != c->claimId) return false;
    memcpy(cfg.psk, pend.psk, 16);
    if (pend.hasName) strcpy(cfg.name, pend.name);
    cfg.hasPsk = true;
    memset(&pend.psk, 0, sizeof(pend.psk));
    pend.have = false;
    if (!halCfgSave(&cfg)) HAL_LOGE(TAG, "the claimed key could not be stored: it is lost at the next restart");
    return true;
}

static bool releaseHandle(const uint8_t *m, size_t n);  // (below)

static void handleFrame(Chan *c, uint8_t *p, size_t n) {
    switch (p[0]) {
        case L_HELLO: {
            uint8_t r[1 + 8 + 16 + 2], ns[16];
            const uint8_t *psk = cfg.hasPsk ? cfg.psk : pend.have ? pend.psk : NULL;
            if (n < 18 || !psk) {
                plainSend(c, L_ERROR, "no psk", 6);
                return;
            }
            xSemaphoreTake(sendLock, portMAX_DELAY);
            if (active == c) {
                active = NULL;
                engineLinkDown();
            }
            xSemaphoreGive(sendLock);
            halRandomBytes(ns, 16);
            deriveKeys(c, psk, p + 2, ns);
            c->claimed = !cfg.hasPsk;
            c->claimId = pend.id;
            c->rxCtr = c->txCtr = 0;
            c->rxAny = false;
            c->state = 1;
            r[0] = 2;
            memcpy(r + 1, g_apMac, 8);
            memcpy(r + 9, ns, 16);
            wr16(r + 25, AP_FW_VERSION);
            plainSend(c, L_HELLO_AP, r, sizeof(r));
            break;
        }
        case L_CONFIG_SET:
            if (c->port->usb) handleConfigSet(c, p + 1, n - 1);  // physical access only
            break;
        case L_CONFIG_GET:
            handleConfigGet(c);
            break;
        case L_CLAIM:
            handleClaim(c, p + 1, n - 1);
            break;
        case L_SEALED: {
            static uint8_t msg[FRAME_MAX];
            uint8_t nonce[13] = {1};
            uint32_t ctr;
            if (c->state < 1 || n < 1 + 4 + MIC_LEN + 1) return;
            ctr = rd32(p + 1);
            if (c->rxAny && ctr <= c->rxCtr) return;
            memcpy(nonce + 1, p + 1, 4);
            uint8_t aad[5] = {L_SEALED, p[1], p[2], p[3], p[4]};
            size_t mlen = n - 5 - MIC_LEN;
            if (!ccmOpen(c->kc2a, nonce, aad, 5, p + 5, mlen, msg)) {
                HAL_LOGW(TAG, "sealed record failed authentication");
                if (c->state == 1) c->state = 0;  // wrong PSK: the coordinator has to start over
                return;
            }
            c->rxCtr = ctr;
            c->rxAny = true;
            if (c == active || c->state == 1) lastRecordUs = halUs();
            if (c->state == 1) {
                if (msg[0] != M_SESSION) return;
                if (c->claimed && !claimCommit(c)) {
                    c->state = 0;  // another claim or a key set over USB came in between
                    return;
                }
                c->claimed = false;
                xSemaphoreTake(sendLock, portMAX_DELAY);
                if (active && active != c) active->state = 0;  // the newest coordinator session wins
                c->state = 2;
                active = c;
                xSemaphoreGive(sendLock);
                HAL_LOGI(TAG, "coordinator session on %s", c->port->name);
            }
            if (msg[0] == M_SESSION) otaSessionUp();  // a new image on trial has proven it reaches the coordinator
            if (!releaseHandle(msg, mlen) && !otaHandle(msg, mlen, c->port->usb)) engineHandle(msg, mlen);
            break;
        }
    }
}

// Release (spec/12 "Release"): the coordinator that holds this AP's key lets the AP go, so that another one can claim
// it. It arrives only in a session, so only the key's holder can send it. The key and the name are erased, E_RELEASED
// says so, then the AP restarts: that also forgets every tag key it held, and opens the claim window of a fresh start
// (CLAIM_WINDOW_S). The body guards against a stray record: anything else is refused and changes nothing.
static const char kRelease[] = "OEPL2-RELEASE";

static bool releaseHandle(const uint8_t *m, size_t n) {
    if (m[0] != M_RELEASE) return false;
    uint8_t st = 1;
    if (n == sizeof(kRelease) && !memcmp(m + 1, kRelease, sizeof(kRelease) - 1)) {
        ApCfg old = cfg;
        cfg.hasPsk = false;
        memset(cfg.psk, 0, sizeof(cfg.psk));
        memset(cfg.name, 0, sizeof(cfg.name));
        ApCfg chk;
        if (halCfgSave(&cfg) && (halCfgLoad(&chk), !chk.hasPsk)) {  // read back: the key must really be gone
            st = 0;
        } else {
            cfg = old;  // not stored: keep the key, or the next restart would bring it back anyway
            st = 2;
        }
    }
    linkSend(E_RELEASED, &st, 1, NULL, 0);
    if (st) {
        HAL_LOGW(TAG, "release refused (%u)", st);
        return true;
    }
    HAL_LOGW(TAG, "released: the link key is erased, restarting (claimable for %d s)", CLAIM_WINDOW_S);
    vTaskDelay(pdMS_TO_TICKS(500));  // E_RELEASED on its way out
    halRestart();
    return true;
}

static void rxBytes(Chan *c, const uint8_t *d, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint8_t b = d[i];
        if (b == SLIP_END) {
            if (c->len >= 3 && !c->ovf) {
                uint16_t crc = crc16(c->buf, c->len - 2);
                if ((crc & 0xFF) == c->buf[c->len - 2] && (crc >> 8) == c->buf[c->len - 1]) handleFrame(c, c->buf, c->len - 2);
                else linkBadFrames++;
            } else if (c->ovf) {
                linkBadFrames++;
            }
            c->len = 0;
            c->esc = c->ovf = false;
            continue;
        }
        if (c->esc) {
            b = b == SLIP_ESC_END ? SLIP_END : b == SLIP_ESC_ESC ? SLIP_ESC : b;
            c->esc = false;
        } else if (b == SLIP_ESC) {
            c->esc = true;
            continue;
        }
        if (c->len < sizeof(c->buf)) c->buf[c->len++] = b;
        else c->ovf = true;
    }
}

uint32_t linkBadFrames;

void linkRx(int port, const uint8_t *d, size_t n) {
#if AP_LINK_PORTS > 1
    xSemaphoreTake(rxLock, portMAX_DELAY);
    rxBytes(&chans[port], d, n);
    xSemaphoreGive(rxLock);
#else
    rxBytes(&chans[port], d, n);
#endif
}

void linkInit(void) {
    sendLock = xSemaphoreCreateMutex();
#if AP_LINK_PORTS > 1
    rxLock = xSemaphoreCreateMutex();
#endif
    for (int i = 0; i < AP_LINK_PORTS; i++) chans[i].port = &halLinkPorts[i];
    halCfgLoad(&cfg);
    halLinkInit();
    HAL_LOGI(TAG, "psk %s, name '%s'", cfg.hasPsk ? "set" : "NOT SET", cfg.name);
}

void linkStart(void) { halLinkStart(); }

void apStart(void) {
    otaBootCheck();  // a new image on trial restarts into the old one unless a coordinator session comes up
    engineInit();    // first: 802.15.4 up and our address known
    linkInit();
    engineStart();
    linkStart();
    HAL_LOGI("main", "OEPL2 AP %04x up (%s)", AP_FW_VERSION, apMarker);
}

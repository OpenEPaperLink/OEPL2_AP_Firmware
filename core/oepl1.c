// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
// OEPL1 bridge: just enough of the OEPL1 tag protocol to see OEPL1 tags and move them to OEPL2 by an OEPL1
// firmware update (docs/oepl1-bridge.md; OEPL2_Protocol spec/13-oepl1-bridge.md). Kept apart from the OEPL2 engine on
// purpose: it uses only engineTx*/engineChannel, its own link records and its own buffers, and builds out with
// AP_OEPL1 0.
//
// Modes (M_OEPL1_CFG): 0 listen: report check-ins and pings, never answer (default). 1 answer: PONG to pings and
// "no data" to check-ins, so tags that lost their AP associate and send full check-ins (board type, battery, fw).
// A tag with an offer (M_OEPL1_OFFER) gets the firmware in the check-in reply, in either mode.
//
// Transfer: the tag asks for 4 KB blocks (E4/E7). A block we have goes out 20 ms after the BlockRequestAck; one we
// don't is fetched from the coordinator first (E_OEPL1_NEED -> M_OEPL1_DATA), with a longer pleaseWait. The next
// block is fetched ahead. One transfer at a time, as the OEPL1 AP does.
#include "hal.h"
#if AP_OEPL1
#include <stdlib.h>
#include <string.h>

#include "ap.h"
#include "oepl1.h"

static const char *TAG = "oepl1";

enum {
    P_AVAIL_DATA_SHORTREQ = 0xE3, P_BLOCK_REQUEST = 0xE4, P_AVAIL_DATA_REQ = 0xE5, P_AVAIL_DATA_INFO = 0xE6,
    P_BLOCK_PARTIAL_REQUEST = 0xE7, P_BLOCK_PART = 0xE8, P_BLOCK_REQUEST_ACK = 0xE9, P_XFER_COMPLETE = 0xEA,
    P_XFER_COMPLETE_ACK = 0xEB, P_CANCEL_XFER = 0xEC, P_PING = 0xED, P_PONG = 0xEE,
};
#define DATATYPE_NOUPDATE 0
#define DATATYPE_FW_UPDATE 3
#define BLOCK_DATA 4096
#ifndef AP_OEPL1_AT_BOOT
#define AP_OEPL1_AT_BOOT 1  // take the block buffers at boot (0 on the EFR32MG21: its heap can't spare them for ever)
#endif
#define PART_DATA 99
#define MAX_PARTS 42
#define WAIT_CACHED_MS 15      // pleaseWait for a block we have (0 or >= 10: smaller values underflow in the tag)
#define WAIT_FETCH_MS 140      // ... for one the coordinator has to send first
#define BURST_MARGIN_MS 5
#define BURST_DEADLINE_MS 380  // the tag listens ~315 ms after pleaseWait - 25: later than this, don't bother
#define BUSY_MS 1200           // another tag's transfer is this recent: the newcomer is cancelled
// A ZBS243 that sent a frame with the ACK-request bit (pings, check-ins, block requests do) waits out the ACK time
// before it listens normally again; a reply that starts before that is lost. Measured: PONGs that went out ~0.4 ms
// after the ping never reached a ZBS243 (Telink tags took them). So replies to such frames wait until this long
// after the frame was received, and the tag's 2 ms ping window is still met.
#define ACK_WAIT_US 950
static int64_t mReplyAt;  // earliest start of the reply to the frame being handled

typedef struct {
    bool used;
    uint8_t mac[8];
    uint32_t imgId, size;
    uint8_t ver[8];
} Offer;

typedef struct {
    uint32_t imgId;
    int16_t block;        // -1: empty
    uint16_t len;         // data bytes of this block (4096, or the rest for the last one)
    uint16_t got;         // bytes received so far
    bool complete;
    uint8_t head[4];              // OEPL1 blockData: size(2) checksum(2), then the data
    uint8_t *seg[BLOCK_DATA / 1024];  // the data in 1 KB pieces: four small allocations still fit a fragmented heap
} Blk;

static void blkRead(const Blk *b, size_t o, uint8_t *dst, size_t n) {  // bytes o.. of head + data
    while (n) {
        size_t k;
        if (o < 4) {
            k = 4 - o < n ? 4 - o : n;
            memcpy(dst, b->head + o, k);
        } else {
            size_t d = o - 4, in = 1024 - (d & 1023);
            k = in < n ? in : n;
            memcpy(dst, b->seg[d >> 10] + (d & 1023), k);
        }
        o += k;
        dst += k;
        n -= k;
    }
}

static void blkFree(Blk *b) {
    for (int i = 0; i < BLOCK_DATA / 1024; i++) free(b->seg[i]);
    free(b);
}

static uint8_t mode;
static uint16_t nextCheckIn = 1;  // minutes, in our "no data" answers
static Offer offers[4];
#ifndef AP_OEPL1_BLOCKS
#define AP_OEPL1_BLOCKS 2
#endif
static Blk *blks[2];  // one stays empty with AP_OEPL1_BLOCKS 1
static uint8_t seq;
static TaskHandle_t task;

// the transfer in progress
static struct {
    bool burst;             // a burst is owed
    uint8_t mac[8];
    uint16_t pan;
    uint8_t block, parts[6];
    uint32_t imgId;
    int64_t atUs, deadlineUs, lastReqUs;
} xs;

static void addSum(uint8_t *p, size_t n) {
    uint8_t t = 0;
    for (size_t i = 1; i < n; i++) t += p[i];
    p[0] = t;
}
static bool sumOk(const uint8_t *p, size_t n) {
    uint8_t t = 0;
    for (size_t i = 1; i < n; i++) t += p[i];
    return p[0] == t;
}

// unicast header on PAN pan, from us to dst; returns its length (21)
static size_t hdr(uint8_t *f, const uint8_t *dst, uint16_t pan) {
    f[0] = 0x41;
    f[1] = 0xCC;
    f[2] = seq++;
    wr16(f + 3, pan);
    memcpy(f + 5, dst, 8);
    memcpy(f + 13, g_apMac, 8);
    return 21;
}

static Offer *offerFor(const uint8_t *mac) {
    for (int i = 0; i < 4; i++)
        if (offers[i].used && !memcmp(offers[i].mac, mac, 8)) return &offers[i];
    return NULL;
}

static Blk *blkFind(uint32_t imgId, uint8_t block) {
    for (int i = 0; i < 2; i++)
        if (blks[i] && blks[i]->block == block && blks[i]->imgId == imgId) return blks[i];
    return NULL;
}

// The 4 KB block buffers: taken at boot (oepl1Reserve, before the engine sizes its tables), else a later 4 KB
// allocation fails on an EFR32MG21 (64 KB RAM) even with more than that free, the heap being fragmented by then.
// Retried when an offer comes and when a tag asks for a block. Without a buffer the AP cannot fetch a block and the
// tag would wait forever: say so.
static bool blkAlloc(void);
void oepl1Reserve(void) {
    if (AP_OEPL1_AT_BOOT) blkAlloc();
}

static bool blkAlloc(void) {
    for (int i = 0; i < AP_OEPL1_BLOCKS; i++)
        if (!blks[i] && (blks[i] = calloc(1, sizeof(Blk)))) {
            blks[i]->block = -1;
            for (int j = 0; j < BLOCK_DATA / 1024; j++)
                if (!(blks[i]->seg[j] = malloc(1024))) {
                    blkFree(blks[i]);
                    blks[i] = NULL;
                    break;
                }
        }
    if (blks[0] || blks[1]) return true;
    static int64_t lastWarn;
    int64_t now = halUs();
    if (!lastWarn || now - lastWarn > 60000000) {
        lastWarn = now;
        linkLog("oepl1: no memory for a 4 KB block buffer (%u bytes free): OEPL1 updates through this AP wait",
                (unsigned)halFreeHeap());
    }
    return false;
}

// no offer left: the block buffers go back to the heap (on an AP that takes them on demand)
static void blkIdle(void) {
    if (AP_OEPL1_AT_BOOT) return;
    for (int i = 0; i < 4; i++)
        if (offers[i].used) return;
    for (int i = 0; i < 2; i++)
        if (blks[i]) {
            blkFree(blks[i]);
            blks[i] = NULL;
        }
}

static void need(const uint8_t *mac, uint32_t imgId, uint8_t block, const Offer *o) {
    if ((uint32_t)block * BLOCK_DATA >= o->size || blkFind(imgId, block)) return;
    if (!blkAlloc()) return;
    Blk *b = blks[0];  // reuse the buffer not holding the block in flight
    if (blks[1] && (!b || (b->block == xs.block && b->imgId == xs.imgId))) b = blks[1];
    if (!b) return;
    b->imgId = imgId;
    b->block = block;
    b->got = 0;
    b->complete = false;
    uint32_t rest = o->size - (uint32_t)block * BLOCK_DATA;
    b->len = rest > BLOCK_DATA ? BLOCK_DATA : rest;
    uint8_t ev[13];
    memcpy(ev, mac, 8);
    wr32(ev + 8, imgId);
    ev[12] = block;
    linkSend(E_OEPL1_NEED, ev, sizeof(ev), NULL, 0);
}

static void report(const uint8_t *mac, uint8_t kind, uint8_t block, uint8_t parts, uint8_t frames, int16_t lateMs) {
    uint8_t ev[15];
    memcpy(ev, mac, 8);
    ev[8] = kind;
    ev[9] = block;
    ev[10] = parts;
    ev[11] = frames;
    wr16(ev + 12, (uint16_t)lateMs);
    linkSend(E_OEPL1_XFER, ev, 14, NULL, 0);
}

static void cancelXfer(const uint8_t *dst, uint16_t pan) {
    uint8_t f[24];
    size_t h = hdr(f, dst, pan);
    f[h] = P_CANCEL_XFER;
    engineTxAt(f, h + 1, mReplyAt);
}

// ---- heard: report check-ins and pings (rate-limited), as before the bridge could answer -----------------------
static void heard(const uint8_t *src, uint8_t type, const uint8_t *pl, size_t pn, int8_t rssi, uint8_t lqi) {
    static struct { uint8_t mac[8]; int64_t t; } seen[16];
    static uint8_t next;
    int64_t now = halUs();
    int slot = -1;
    for (int i = 0; i < 16; i++)
        if (!memcmp(seen[i].mac, src, 8)) {
            slot = i;
            break;
        }
    if (slot >= 0 && now - seen[slot].t < 60000000 && type != P_AVAIL_DATA_REQ) return;  // full ones carry hwType
    if (slot >= 0 && now - seen[slot].t < 10000000) return;
    if (slot < 0) {
        slot = next;
        next = (next + 1) % 16;
        memcpy(seen[slot].mac, src, 8);
    }
    seen[slot].t = now;
    uint8_t ev[8 + 4 + 24];
    if (pn > 24) pn = 24;
    memcpy(ev, src, 8);
    ev[8] = type;
    ev[9] = (uint8_t)rssi;
    ev[10] = lqi;
    ev[11] = engineChannel();
    memcpy(ev + 12, pl, pn);
    linkSend(E_OEPL1, ev, 12 + pn, NULL, 0);
}

// ---- the tag's frames ----------------------------------------------------------------------------------------------
static struct { uint32_t n, fail; int64_t maxUs, sumUs, lastLog; } pongStat;  // reported in E_LOG every 10 s

static void onPing(const uint8_t *src, uint16_t srcPan, int64_t rxUs) {
    uint8_t f[24];
    size_t h = hdr(f, src, srcPan);
    f[h] = P_PONG;
    f[h + 1] = engineChannel();  // the tag checks it against the channel it is probing
    int r = engineTxAt(f, h + 2, mReplyAt);
    int64_t now = halUs(), d = now - rxUs;  // ping received -> our PONG sent (the tag listens 2 ms)
    pongStat.n++;
    pongStat.fail += r != 0;
    pongStat.sumUs += d;
    if (d > pongStat.maxUs) pongStat.maxUs = d;
    if (now - pongStat.lastLog > 10000000) {
        linkLog("oepl1: %lu pongs (%lu failed), ping->pong done avg %lu us, max %lu us", (unsigned long)pongStat.n,
                (unsigned long)pongStat.fail, (unsigned long)(pongStat.sumUs / pongStat.n), (unsigned long)pongStat.maxUs);
        memset(&pongStat, 0, sizeof(pongStat));
        pongStat.lastLog = now;
    }
}

static void onAvailDataReq(const uint8_t *src, uint16_t dstPan, bool offerOnly) {
    Offer *o = offerFor(src);
    if (!o && offerOnly) return;
    uint8_t f[48], *d;
    size_t h = hdr(f, src, dstPan);
    f[h] = P_AVAIL_DATA_INFO;
    d = f + h + 1;  // checksum dataVer(8) dataSize(4) dataType dataTypeArgument nextCheckIn(2)
    memset(d, 0, 16);
    if (o) {
#ifdef OEPL1_DIAG
        linkLog("oepl1 diag: check-in of %02x%02x answered with the firmware offer (img %lu)", src[1], src[0], (unsigned long)o->imgId);
#endif
        memcpy(d + 1, o->ver, 8);
        wr32(d + 9, o->size);
        d[13] = DATATYPE_FW_UPDATE;
    } else
        d[13] = DATATYPE_NOUPDATE;
    wr16(d + 15, nextCheckIn);
    addSum(d, 16);
    engineTxAt(f, h + 1 + 16, mReplyAt);
}

static void onBlockRequest(const uint8_t *src, uint16_t pan, const uint8_t *br, size_t bn) {
    // blockRequest: checksum ver(8) blockId type parts(6)
    if (bn < 17 || !sumOk(br, 17)) return;
    Offer *o = offerFor(src);
    int64_t now = halUs();
    if (xs.lastReqUs && memcmp(xs.mac, src, 8) && now - xs.lastReqUs < BUSY_MS * 1000LL) {
        cancelXfer(src, pan);  // one transfer at a time: this tag tries again later
        report(src, 2, br[9], 0, 0, 0);
        return;
    }
    if (!o || memcmp(br + 1, o->ver, 8) || (uint32_t)br[9] * BLOCK_DATA >= o->size) {
        cancelXfer(src, pan);
        report(src, 2, br[9], 0, 0, 0);
        return;
    }
    memcpy(xs.mac, src, 8);
    xs.pan = pan;
    xs.block = br[9];
    memcpy(xs.parts, br + 11, 6);
    xs.imgId = o->imgId;
    xs.lastReqUs = now;
    Blk *b = blkFind(o->imgId, xs.block);
    uint16_t pw = b && b->complete ? WAIT_CACHED_MS : WAIT_FETCH_MS;
    uint8_t f[28];
    size_t h = hdr(f, src, pan);
    f[h] = P_BLOCK_REQUEST_ACK;
    f[h + 1] = 0;
    wr16(f + h + 2, pw);
    addSum(f + h + 1, 3);
    engineTxAt(f, h + 4, mReplyAt);
    if (!b) need(src, o->imgId, xs.block, o);
    xs.atUs = now + (pw + BURST_MARGIN_MS) * 1000LL;
    xs.deadlineUs = now + BURST_DEADLINE_MS * 1000LL;
    xs.burst = true;
    xTaskNotifyGive(task);
}

static void onXferComplete(const uint8_t *src, uint16_t pan) {
    uint8_t f[24];
    size_t h = hdr(f, src, pan);
    f[h] = P_XFER_COMPLETE_ACK;
    engineTxAt(f, h + 1, mReplyAt);
    Offer *o = offerFor(src);
    if (o) {
        report(src, 1, 0, 0, 0, 0);
        o->used = false;  // done: later check-ins get "no data" (the tag applies the image and boots OEPL2)
        blkIdle();
        HAL_LOGI(TAG, "transfer complete");
    }
    if (!memcmp(xs.mac, src, 8)) xs.lastReqUs = 0;
}

void oepl1Frame(const uint8_t *f, size_t len, int8_t rssi, uint8_t lqi, int64_t rxUs) {
    const uint8_t *src;
    uint8_t type;
    uint16_t pan;
    size_t off;
    bool bcast;
    if (f[0] == 0x21 && f[1] == 0xC8 && len >= 18) {  // broadcast: seq dstPan(2) dst FFFF srcPan(2) src(8)
        bcast = true;
        off = 17;
        src = f + 9;
        pan = rd16(f + 7);
    } else if (f[0] == 0x41 && f[1] == 0xCC && len >= 22) {  // unicast: seq pan(2) dst(8) src(8)
        bcast = false;
        off = 21;
        src = f + 13;
        pan = rd16(f + 3);
        if (memcmp(f + 5, g_apMac, 8)) {  // to another AP
#ifdef OEPL1_DIAG
            if (f[21] == P_BLOCK_REQUEST || f[21] == P_BLOCK_PARTIAL_REQUEST)
                linkLog("oepl1 diag: block request from %02x%02x to %02x%02x..%02x%02x, not us (%02x%02x..%02x%02x)", f[14], f[13],
                        f[12], f[11], f[6], f[5], g_apMac[7], g_apMac[6], g_apMac[1], g_apMac[0]);
#endif
            return;
        }
    } else
        return;
    type = f[off];
    const uint8_t *pl = f + off + 1;
    size_t pn = len - off - 1;
    int64_t age = halUs() - rxUs;  // a reply the tag no longer listens for only costs airtime
    mReplyAt = (f[0] & 0x20) ? rxUs + ACK_WAIT_US : 0;
    bool answer = mode >= 1;
    if (bcast && type == P_PING) {
        if ((answer || offerFor(src)) && age < 5000) onPing(src, pan, rxUs);
        heard(src, type, pl, pn, rssi, lqi);
    } else if (bcast && (type == P_AVAIL_DATA_REQ || type == P_AVAIL_DATA_SHORTREQ)) {
        if (age < 5000) onAvailDataReq(src, rd16(f + 3), !answer);
        heard(src, type, pl, pn, rssi, lqi);
    } else if (!bcast && (type == P_BLOCK_REQUEST || type == P_BLOCK_PARTIAL_REQUEST)) {
#ifdef OEPL1_DIAG
        {
            static int64_t lastDiag;
            int64_t nowd = halUs();
            if (age >= 7000 || nowd - lastDiag > 2000000) {
                lastDiag = nowd;
                linkLog("oepl1 diag: block request from %02x%02x, age %ld us, %u bytes, offer %s", src[1], src[0], (long)age,
                        (unsigned)pn, offerFor(src) ? "yes" : "NO");
            }
        }
#endif
        if (age < 7000) onBlockRequest(src, pan, pl, pn);
    } else if (!bcast && type == P_XFER_COMPLETE) {
        onXferComplete(src, pan);
    }
}

// ---- coordinator -------------------------------------------------------------------------------------------------
bool oepl1Handle(const uint8_t *m, size_t n) {
    switch (m[0]) {
        case M_OEPL1_CFG:
            if (n >= 4) {
                mode = m[1];
                nextCheckIn = rd16(m + 2) ? rd16(m + 2) : 1;
                HAL_LOGI(TAG, "mode %u, next check-in %u min", mode, nextCheckIn);
            }
            return true;
        case M_OEPL1_OFFER:
            if (n >= 25) {
                Offer *o = offerFor(m + 1);
                uint32_t size = rd32(m + 13);
                if (!size) {
                    if (o) o->used = false;
                    blkIdle();
                    return true;
                }
                if (!o)
                    for (int i = 0; i < 4 && !o; i++)
                        if (!offers[i].used) o = &offers[i];
                if (!o) o = &offers[0];
                blkAlloc();  // 8 KB (4 KB on an EFR32MG21), only for an AP that migrates tags
                o->used = true;
                memcpy(o->mac, m + 1, 8);
                o->imgId = rd32(m + 9);
                o->size = size;
                memcpy(o->ver, m + 17, 8);
#ifdef OEPL1_DIAG
                linkLog("oepl1 diag: offer %02x%02x for img %lu, %lu bytes, slot %d, block buffers %s", m[2], m[1],
                        (unsigned long)o->imgId, (unsigned long)size, (int)(o - offers), blks[0] ? "ok" : "NONE");
#endif
            }
            return true;
        case M_OEPL1_DATA:  // imageId(4) block offset(2) data
            if (n >= 8) {
                Blk *b = blkFind(rd32(m + 1), m[5]);
                uint16_t off = rd16(m + 6);
                size_t dl = n - 8;
                if (!b || b->complete || off != b->got || off + dl > b->len) return true;
                for (size_t c = 0; c < dl;) {  // into the 1 KB pieces (the coordinator sends 1 KB-aligned records)
                    size_t d = off + c, k = 1024 - (d & 1023);
                    if (k > dl - c) k = dl - c;
                    memcpy(b->seg[d >> 10] + (d & 1023), m + 8 + c, k);
                    c += k;
                }
                b->got += dl;
                if (b->got == b->len) {
                    uint16_t sum = 0;
                    for (uint16_t i = 0; i < b->len; i++) sum += b->seg[i >> 10][i & 1023];
                    wr16(b->head, b->len);
                    wr16(b->head + 2, sum);
                    b->complete = true;
                    if (xs.burst) xTaskNotifyGive(task);
                }
            }
            return true;
    }
    return false;
}

// ---- burst: from its own task, one part per engine-lock round, so OEPL2 tags are still answered in between -----
static void burstTask(void *arg) {
    (void)arg;
    static uint8_t list[MAX_PARTS];
    for (;;) {
        ulTaskNotifyTake(pdTRUE, xs.burst ? pdMS_TO_TICKS(2) : portMAX_DELAY);
        if (!xs.burst) continue;
        // blks[], offers and xs belong to the engine lock: the link task changes them (oepl1Handle), and blkIdle()
        // frees the blocks when an offer is withdrawn. Taken for each look and each frame, not across the burst.
        engineLock();
        int64_t now = halUs();
        Blk *b = blkFind(xs.imgId, xs.block);
        if (now > xs.deadlineUs) {  // the block did not come in time: the tag asks again
            xs.burst = false;
            engineUnlock();
            continue;
        }
        if (now < xs.atUs || !b || !b->complete) {
            engineUnlock();
            continue;
        }
        xs.burst = false;
        // the requested parts (only those the block has), then repeated, up to twice their number (max 42)
        uint8_t nParts = (4 + b->len + PART_DATA - 1) / PART_DATA, req = 0, frames, n = 0;
        for (uint8_t c = 0; c < nParts; c++)
            if (xs.parts[c / 8] & (1 << (c % 8))) req++;
        if (!req) {
            xs.parts[0] |= 1;
            req = 1;
        }
        frames = req * 2 > MAX_PARTS ? MAX_PARTS : req * 2;
        while (n < frames)
            for (uint8_t c = 0; c < nParts && n < frames; c++)
                if (xs.parts[c / 8] & (1 << (c % 8))) list[n++] = c;
        int16_t late = (int16_t)((now - xs.atUs) / 1000);
        uint8_t mac[8], block = xs.block;
        uint32_t imgId = xs.imgId;
        memcpy(mac, xs.mac, 8);
        engineUnlock();
        for (uint8_t i = 0; i < frames; i++) {
            uint8_t f[127], p = list[i];
            engineLock();
            b = blkFind(imgId, block);  // still there? (withdrawn meanwhile: freed)
            if (!b || !b->complete || xs.burst) {
                engineUnlock();
                break;  // gone, or a new request meanwhile (the tag gave up on this burst)
            }
            size_t h = hdr(f, mac, xs.pan);
            f[h] = P_BLOCK_PART;
            uint8_t *d = f + h + 1;  // checksum blockId blockPart data(99)
            d[1] = block;
            d[2] = p;
            memset(d + 3, 0, PART_DATA);
            size_t o = (size_t)p * PART_DATA, avail = 4 + (size_t)b->len > o ? 4 + b->len - o : 0;
            blkRead(b, o, d + 3, avail < PART_DATA ? avail : PART_DATA);
            addSum(d, 3 + PART_DATA);
            engineTxLocked(f, h + 1 + 3 + PART_DATA);
            engineUnlock();
        }
        engineLock();
        report(mac, 0, block, req, frames, late);
        // the next block, ahead of its request
        Offer *o = offerFor(mac);
        if (o) need(mac, o->imgId, block + 1, o);
        engineUnlock();
    }
}

void oepl1Init(void) {
    xTaskCreate(burstTask, "oepl1", HAL_STACK(3072), NULL, 11, &task);
}
#endif

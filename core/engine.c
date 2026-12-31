// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
// Tag-facing side of the AP: answers JOIN, DISCOVER, CHECKIN and BLOCK_REQ locally from what the coordinator pushed.
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "ap.h"
#include "crypto.h"
#include "oepl1.h"

static const char *TAG = "engine";

#define MAX_IMGS 32       // image descriptors (small); the data lives in the chunk cache
#define MAX_CMD 24
#define CHUNK 1024        // the cache unit: coordinator chunks of 1 KB
#define READAHEAD 2       // chunks fetched ahead of a tag's transfer, so it rarely waits
#if AP_CHIP == 21
#define NEED_MAX 5  // MG21: the link's receive ring holds 6 KB; 5 chunks cover a 4 KB block, without read-ahead
#endif
#define WAIT_MS 120       // BLOCK_WAIT: how long the tag should listen for the burst we owe it
#define PEND_MAX_MS 1500  // a deferred BLOCK_REQ is served when its chunks arrive within this time
// ask the coordinator again for a chunk when none arrived for this long: before the tag asks again (WAIT_MS), but on a
// slow link (UART) not before one chunk can make it. NEED_LOST_MS: a chunk that others overtook is lost
#ifndef AP_NEED_REPEAT_MS
#define AP_NEED_REPEAT_MS 100
#endif
#define NEED_LOST_MS (8 * AP_NEED_REPEAT_MS)
#define KEY_ASK_MS 1000   // per tag: at most one key request (E_AUTHFAIL "no key") per second
#define AUTHFAIL_PER_S 20 // all E_AUTHFAIL together (forged frames from random MACs pass the per-tag limit), burst 40

enum {  // tag <-> AP message types
    T_JOIN_REQ = 0x01, T_JOIN_WAIT = 0x02, T_DISCOVER = 0x03, T_PART_AUTH = 0x05, T_BLOCK_WAIT = 0x07,
    T_JOIN_ACCEPT = 0x41, T_AP_HERE = 0x42, T_REPLY = 0x52, T_BLOCK_REQ = 0x53, T_PART = 0x54,
    T_ASSOC = 0x55, T_ASSOC_ACK = 0x56, T_ACK = 0x06,
    T_CHECKIN = 0x57,  // flags + only what is new (OEPL2_Protocol spec/05-checkin.md); the old 0x51 (tag fw < 001B) is not answered
};
#define ASSOC_MAX_PARTS 8
#define ASSOC_PART_MAX 96
#define KEYID_AP 2
#define IMG_FLAG_AUTH_ONLY 0x01

typedef struct {
    uint8_t mac[8];
    uint8_t ka[16];
    uint32_t lastCtr;
    uint32_t lastActiveMs;     // last valid frame or TAG_SET: the least recent one is evicted when the table is full
    uint32_t lastHomeMs;       // last CHECKIN, BLOCK_REQ or identify through this AP (0: none): the tag lives here
    uint32_t lastHeardReportMs;
    uint32_t pendMs, pendCtr;  // a BLOCK_REQ deferred until its chunks arrive (pendMs 0: none)
    uint16_t cmdSeq, interval;
    uint16_t tagIval;          // the interval the tag last reported (TLV 02, sent only when it changes)
    bool used, hasKey, haveCtr;
    uint8_t cmdFlags, cmdLen, cmd[MAX_CMD];
    uint8_t joinMode;  // the JOIN_ACCEPT frame itself, while pairing, is in joinSlots
    uint8_t pendReq[19];
} Tag;

// Identify reassembly and JOIN_ACCEPT frames: small pools taken at boot (engineInit), never from the heap at run
// time. A malloc there could fail on a fragmented heap (EFR32MG21) and the AP then answered nothing: the tag sent its
// identify at every check-in for ever, or could not pair.
#ifndef AP_ASSOC_SLOTS
#define AP_ASSOC_SLOTS 4  // tags sending their identify at the same moment
#endif
#ifndef AP_JOIN_SLOTS
#define AP_JOIN_SLOTS 8   // tags being paired at the same time (JOIN_SET with a frame)
#endif
#define ASSOC_SLOT_MS 10000  // a slot whose identify did not complete is free again after this
#define ASSOC_DONE_MS 1000   // parts arriving this soon after their identify completed are resends: ACK them all
typedef struct {
    uint8_t mac[8];
    bool used;
    uint32_t sinceMs, doneMs;  // doneMs: when this tag's identify completed (the slot is free again by then)
    uint8_t len[ASSOC_MAX_PARTS], mask, total;
    uint8_t data[ASSOC_MAX_PARTS * ASSOC_PART_MAX];
} AssocSlot;
typedef struct {
    uint8_t mac[8];
    uint8_t len;  // 0: free
    uint8_t frame[127];
} JoinSlot;
static AssocSlot *assocSlots;
static JoinSlot *joinSlots;

typedef struct {
    bool used;
    uint32_t id, total;
    uint8_t type, flags;
    uint32_t lastUseMs, missingMs;
} Img;

typedef struct {
    bool valid;
    uint32_t id;
    uint16_t idx, len;
    uint32_t lastUseMs;
    uint8_t *data;
} Chunk;

typedef struct {
    uint32_t id, ms;
    uint16_t idx;
} Need;

uint8_t g_apMac[8];
static Tag *tags;
static int maxTags;
static Img imgs[MAX_IMGS];
static Chunk *chunks;
static int nChunks;
static int lentChunks;  // buffers freed for the scan task (data NULL), taken back in chunkStore
static Need needs[32];
static uint8_t needNext;
static struct { uint8_t mac[8]; uint32_t ms; } keyAsked[16];
static uint8_t keyAskedNext;
static struct {  // E_STATS
    uint32_t blockReqs, served, deferred, waits, pendServed, needSent, chunkIn, chunkEvict, tagEvict, keyAsk;
} st;
static SemaphoreHandle_t lock;
static uint8_t channel = 20;
uint8_t engineChannel(void) { return channel; }
static uint16_t session;
static bool haveSession;
static uint32_t txN;  // counter within the session
static bool askedSession;
static uint8_t seq;
static int16_t paceGapQ = -1;  // benchmark override of the tag's gapQ (-1: use the tag's)
static int8_t paceAck = -1;    // -1 tag's, 0 off, 1 on

uint32_t msNow(void) { return (uint32_t)(halUs() / 1000) | 1; }

// ---- radio ---------------------------------------------------------------------------------------------------------
struct rxItem {
    int64_t us;  // when it was received (the OEPL1 bridge drops requests it is too late to answer)
    int8_t rssi;
    uint8_t lqi;
    uint8_t len;
    uint8_t f[127];
};
static QueueHandle_t rxq;

static uint32_t lastServedMs;  // the last frame for us, of any tag
// The last valid frame of a tag that uses this AP, or answer to an OEPL1 tag. Not the tags in the table: the
// coordinator gives every AP the keys of all tags.
static uint32_t lastTagMs;
#define TAGS_HERE_MS (15 * 60 * 1000)
static volatile bool away;  // measuring another channel (scan.c)

bool HAL_ISR engineRxIsr(const uint8_t *f, size_t len, int8_t rssi, uint8_t lqi, int64_t us) {
    static struct rxItem it;  // one radio, so one interrupt at a time
    BaseType_t w = pdFALSE;
    if (len < 3 || len > 125) return false;
    if (away) {
        scanFrame(f, len, rssi, false);
        return false;
    }
    it.us = us;
    it.rssi = rssi;
    it.lqi = lqi;
    it.len = len;
    memcpy(it.f, f, len);
    xQueueSendFromISR(rxq, &it, &w);
    return w == pdTRUE;
}

// send one MAC frame (without FCS). retries: extra attempts on no-ACK / CCA failure. returns 0 ok, 1 no ack, 2 error
static bool noCca;  // engineTxAt: transmit without clear-channel assessment
static volatile bool rfOn = true;  // M_RF_ENABLE: off = no transmissions, received frames dropped
static volatile bool joinOpen = true;  // M_JOIN_OPEN: closed = JOIN_REQ of tags without a JOIN_SET entry ignored

static int radioTx(const uint8_t *f, size_t len, int retries, int *attemptsUsed) {
    int r = HAL_TX_FAIL, a;
    if (!rfOn) {
        if (attemptsUsed) *attemptsUsed = 0;
        return 2;
    }
    for (a = 0; a <= retries; a++) {
        r = halRadioTx(f, len, !noCca);
        if (r == HAL_TX_REFUSED) {
            r = HAL_TX_FAIL;
            vTaskDelay(1);
            continue;
        }
        if (r == HAL_TX_OK) break;
        halDelayUs(300 + halRandom() % 400);  // channel busy / no ACK: back off a little before retrying
    }
    if (attemptsUsed) *attemptsUsed = a < retries + 1 ? a + 1 : retries + 1;
    halRadioReceive();
    return r;
}

int engineTxLocked(const uint8_t *f, size_t len) { return radioTx(f, len, 0, NULL); }

int engineTxAt(const uint8_t *f, size_t len, int64_t notBeforeUs) {
    int64_t w = notBeforeUs - halUs();
    lastTagMs = msNow();
    if (w > 0 && w < 5000) halDelayUs(w);
    noCca = true;  // a reply in a tag's short listening window: on time beats a channel check
    int r = radioTx(f, len, 0, NULL);
    noCca = false;
    return r;
}

int engineTx(const uint8_t *f, size_t len) {
    xSemaphoreTake(lock, portMAX_DELAY);
    int r = radioTx(f, len, 0, NULL);
    xSemaphoreGive(lock);
    return r;
}

static size_t header(uint8_t *f, const uint8_t *dst, bool ackReq) {
    f[0] = ackReq ? 0x61 : 0x41;
    f[1] = 0xCC;
    f[2] = ++seq;
    f[3] = OEPL2_PAN & 0xFF;
    f[4] = OEPL2_PAN >> 8;
    memcpy(f + 5, dst, 8);
    memcpy(f + 13, g_apMac, 8);
    return 21;
}

// next AP counter, or false when the session is used up
static bool nextCtr(uint32_t *ctr) {
    if (!haveSession || txN > 0xFFFF) return false;
    *ctr = ((uint32_t)session << 16) | txN++;
    if (txN >= 0xFF00 && !askedSession) {
        askedSession = true;
        linkSend(E_NEED_SESSION, NULL, 0, NULL, 0);
    }
    return true;
}

// header + type + ctr + sealed body. Returns frame length or 0.
static size_t sealFrame(uint8_t *f, const Tag *t, uint8_t type, const uint8_t *body, size_t blen, bool ackReq) {
    uint32_t ctr;
    uint8_t nonce[13];
    if (!t->hasKey || !nextCtr(&ctr)) return 0;
    size_t h = header(f, t->mac, ackReq);
    f[h] = type;
    wr32(f + h + 1, ctr);
    memcpy(nonce, g_apMac, 8);
    wr32(nonce + 8, ctr);
    nonce[12] = KEYID_AP;
    ccmSeal(t->ka, nonce, f, h + 5, body, blen, f + h + 5);
    return h + 5 + blen + MIC_LEN;
}

// ---- state ---------------------------------------------------------------------------------------------------------
static AssocSlot *assocFind(const uint8_t *mac) {
    for (int i = 0; i < AP_ASSOC_SLOTS; i++)
        if (assocSlots[i].used && !memcmp(assocSlots[i].mac, mac, 8)) return &assocSlots[i];
    return NULL;
}

static JoinSlot *joinFind(const uint8_t *mac) {
    for (int i = 0; i < AP_JOIN_SLOTS; i++)
        if (joinSlots[i].len && !memcmp(joinSlots[i].mac, mac, 8)) return &joinSlots[i];
    return NULL;
}

static void tagClear(Tag *t) {
    AssocSlot *a = assocFind(t->mac);
    JoinSlot *j = joinFind(t->mac);
    if (a) a->used = false;
    if (j) j->len = 0;
    memset(t, 0, sizeof(*t));
}

// A tag that checked in here within three of its intervals (90 s at least, 2 h at most) lives on this AP. Tags that
// only passed by (a scan from another AP's tag, a key given on demand for one DISCOVER) don't.
static bool livesHere(const Tag *t, uint32_t now) {
    if (!t->lastHomeMs) return false;
    uint32_t ival = t->tagIval ? t->tagIval : t->interval;
    uint32_t win = 3 * ival * 1000;
    if (win < 90000) win = 90000;
    if (win > 7200000) win = 7200000;
    return now - t->lastHomeMs < win;
}

// The table is full: drop the tag that has been quiet longest, preferring one that doesn't live here and then one with
// nothing pending for it. Without the first rule, on a small table (EFR32MG21: 16) every scan by another AP's tag
// pushed out a tag that lives here, which then needed its key again at its next check-in, and so on: a tag could
// lose its key between every two check-ins and never finish a firmware update. The coordinator hears of an eviction
// (E_TAG_EVICTED) and gives the key back when the tag shows up again (key on demand).
static Tag *evictOne(void) {
    Tag *best = NULL;
    uint32_t now = msNow();
    for (int pass = 0; pass < 3 && !best; pass++)
        for (int i = 0; i < maxTags; i++) {
            Tag *t = &tags[i];
            bool busy = t->cmdLen || t->joinMode || assocFind(t->mac) || t->pendMs;
            if (pass == 0 && (busy || livesHere(t, now))) continue;
            if (pass == 1 && busy) continue;
            if (!best || (int32_t)(t->lastActiveMs - best->lastActiveMs) < 0) best = t;
        }
    if (best) {
        linkSend(E_TAG_EVICTED, best->mac, 8, NULL, 0);
        st.tagEvict++;
        tagClear(best);
    }
    return best;
}

static Tag *findTag(const uint8_t *mac, bool create) {
    Tag *freeT = NULL;
    for (int i = 0; i < maxTags; i++) {
        if (tags[i].used && !memcmp(tags[i].mac, mac, 8)) return &tags[i];
        if (!tags[i].used && !freeT) freeT = &tags[i];
    }
    if (!create) return NULL;
    if (!freeT) freeT = evictOne();
    if (!freeT) return NULL;
    memset(freeT, 0, sizeof(*freeT));
    freeT->used = true;
    freeT->interval = 30;
    freeT->lastActiveMs = msNow();
    memcpy(freeT->mac, mac, 8);
    return freeT;
}

// rate limit for key requests: true if this tag may be asked for now
static bool keyAskOk(const uint8_t *mac) {
    uint32_t now = msNow();
    for (int i = 0; i < 16; i++)
        if (!memcmp(keyAsked[i].mac, mac, 8)) {
            if (now - keyAsked[i].ms < KEY_ASK_MS) return false;
            keyAsked[i].ms = now;
            return true;
        }
    memcpy(keyAsked[keyAskedNext].mac, mac, 8);
    keyAsked[keyAskedNext].ms = now;
    keyAskedNext = (keyAskedNext + 1) % 16;
    return true;
}

static Img *findImg(uint32_t id) {
    for (int i = 0; i < MAX_IMGS; i++)
        if (imgs[i].used && imgs[i].id == id) return &imgs[i];
    return NULL;
}

static void chunksDrop(uint32_t id) {
    for (int i = 0; i < nChunks; i++)
        if (chunks[i].valid && chunks[i].id == id) chunks[i].valid = false;
}

static void imgFree(Img *im) {
    chunksDrop(im->id);
    memset(im, 0, sizeof(*im));
}

static Img *imgCreate(uint32_t id, uint32_t total, uint8_t type, uint8_t flags) {
    Img *im = findImg(id);
    if (!im) {
        for (int i = 0; i < MAX_IMGS && !im; i++)
            if (!imgs[i].used) im = &imgs[i];
        if (!im) {  // descriptors full: drop the least recently used image
            im = &imgs[0];
            for (int i = 1; i < MAX_IMGS; i++)
                if ((int32_t)(imgs[i].lastUseMs - im->lastUseMs) < 0) im = &imgs[i];
            imgFree(im);
        }
        im->used = true;
        im->id = id;
        im->lastUseMs = msNow();
    }
    im->total = total;
    im->type = type;
    im->flags = flags;
    return im;
}

static Chunk *chunkFind(uint32_t id, uint16_t idx) {
    for (int i = 0; i < nChunks; i++)
        if (chunks[i].valid && chunks[i].id == id && chunks[i].idx == idx) return &chunks[i];
    return NULL;
}

int engineLendChunks(int n) {
    int freed = 0;
    while (freed < n && nChunks - lentChunks > 4) {  // keep a whole 4 KB block's worth
        Chunk *c = NULL;
        for (int i = 0; i < nChunks; i++)  // an empty one first, else the least recently used
            if (chunks[i].data && (!c || (c->valid && (!chunks[i].valid || (int32_t)(chunks[i].lastUseMs - c->lastUseMs) < 0))))
                c = &chunks[i];
        if (!c) break;
        c->valid = false;
        free(c->data);
        c->data = NULL;
        lentChunks++;
        freed++;
    }
    return freed;
}

static void chunksBack(void) {
    if (!lentChunks || scanActive()) return;  // (the scan task's stack is freed a moment after it ends)
    for (int i = 0; i < nChunks && lentChunks; i++)
        if (!chunks[i].data) {
            if (!(chunks[i].data = malloc(CHUNK))) return;  // not yet: the next chunk tries again
            lentChunks--;
        }
}

static void chunkStore(uint32_t id, uint16_t idx, const uint8_t *d, size_t len) {
    chunksBack();
    Chunk *c = chunkFind(id, idx);
    if (!c) {
        for (int i = 0; i < nChunks && !c; i++)
            if (!chunks[i].valid && chunks[i].data) c = &chunks[i];
        if (!c) {  // full: the least recently used chunk goes
            for (int i = 0; i < nChunks; i++)
                if (chunks[i].data && (!c || (int32_t)(chunks[i].lastUseMs - c->lastUseMs) < 0)) c = &chunks[i];
            if (!c) return;  // cannot happen: at least 4 buffers are never lent
            st.chunkEvict++;
        }
    }
    c->valid = true;
    c->id = id;
    c->idx = idx;
    c->len = len;
    c->lastUseMs = msNow();
    memcpy(c->data, d, len);
    st.chunkIn++;
    for (int i = 0; i < 32; i++)  // no longer outstanding
        if (needs[i].ms && needs[i].id == id && needs[i].idx == idx) needs[i].ms = 0;
}

// bytes [off, off + len) of an image all in the cache?
static bool haveRange(const Img *im, uint32_t off, uint32_t len) {
    for (uint32_t c = off / CHUNK; c <= (off + len - 1) / CHUNK; c++)
        if (!chunkFind(im->id, c)) return false;
    return true;
}

static void copyRange(const Img *im, uint32_t off, uint32_t len, uint8_t *out) {
    while (len) {
        Chunk *c = chunkFind(im->id, off / CHUNK);
        uint32_t o = off % CHUNK, n = CHUNK - o;
        if (n > len) n = len;
        c->lastUseMs = msNow();
        memcpy(out, c->data + o, n);
        out += n;
        off += n;
        len -= n;
    }
}

static uint32_t lastChunkMs;  // when a chunk last arrived

static bool needRecent(uint32_t id, uint16_t idx) {
    uint32_t now = msNow();
    bool flowing = now - lastChunkMs < AP_NEED_REPEAT_MS;  // the link is in order: ours may be right behind this one
    for (int i = 0; i < 32; i++)
        if (needs[i].ms && needs[i].id == id && needs[i].idx == idx &&
            now - needs[i].ms < (flowing ? NEED_LOST_MS : AP_NEED_REPEAT_MS))
            return true;
    return false;
}

// ask the coordinator for the missing chunks among [first, first + count), one E_BLOCK_NEED per run
static void needChunks(const Img *im, uint16_t first, uint16_t count) {
    uint16_t last = (im->total + CHUNK - 1) / CHUNK;
    if (first + count > last) count = first < last ? last - first : 0;
#ifdef NEED_MAX
    if (count > NEED_MAX) count = NEED_MAX;  // what arrives at once must fit the receive ring (the rest: asked later)
#endif
    for (uint16_t i = 0; i < count;) {
        uint16_t c = first + i;
        if (chunkFind(im->id, c) || needRecent(im->id, c)) {
            i++;
            continue;
        }
        uint8_t run = 0;
        while (i < count && run < 8 && !chunkFind(im->id, first + i) && !needRecent(im->id, first + i)) {
            needs[needNext].id = im->id;
            needs[needNext].idx = first + i;
            needs[needNext].ms = msNow();
            needNext = (needNext + 1) % 32;
            run++;
            i++;
        }
        uint8_t ev[7];
        wr32(ev, im->id);
        wr16(ev + 4, c);
        ev[6] = run;
        linkSend(E_BLOCK_NEED, ev, sizeof(ev), NULL, 0);
        st.needSent++;
    }
}

static uint16_t countTags(void) {
    uint16_t n = 0;
    for (int i = 0; i < maxTags; i++) n += tags[i].used && tags[i].hasKey;
    return n;
}

static uint8_t countImgs(void) {
    uint8_t n = 0;
    for (int i = 0; i < MAX_IMGS; i++) n += imgs[i].used;
    return n;
}

static void servePending(uint32_t id);
static void needForPending(const Img *im);

// ---- coordinator messages -----------------------------------------------------------------------------------------
void engineHandle(const uint8_t *m, size_t n) {
    xSemaphoreTake(lock, portMAX_DELAY);
    switch (m[0]) {
        case M_SESSION:
            if (n >= 15) {
                session = rd16(m + 1);
                scanStop();
                txN = 0;
                haveSession = true;
                askedSession = false;
                if (m[11] != channel) {
                    channel = m[11];
                    halRadioChannel(channel);
                }
                halRadioTxPower((int8_t)m[14]);
                uint8_t r[25 + 48];
                uint16_t nt = countTags();
                size_t ml = strlen(apMarker);
                memcpy(r, g_apMac, 8);
                wr16(r + 8, AP_FW_VERSION);
                r[10] = nt > 255 ? 255 : nt;
                r[11] = countImgs();
                r[12] = AP_CHIP;
                r[13] = channel;
                r[14] = otaState();
                // fw 0303: capacity, for the coordinator's key placement
                wr16(r + 15, maxTags);
                wr16(r + 17, nChunks);
                wr32(r + 19, halFreeHeap());
                wr16(r + 23, nt);
                if (ml > 48) ml = 48;
                memcpy(r + 25, apMarker, ml);  // chip/link/version: which update images fit this AP
                linkSend(E_AP_READY, r, 25 + ml, NULL, 0);
                {
                    int8_t p = halRadioTxPowerGet();
                    linkSend(E_TXPOWER, &p, 1, NULL, 0);  // what the radio applied
                }
                HAL_LOGI(TAG, "session %u, channel %u", session, channel);
            }
            break;
        case M_TAG_SET:
            if (n >= 29) {
                Tag *t = findTag(m + 1, true);
                if (t) {
                    uint32_t c = rd32(m + 25);
                    if (t->hasKey && memcmp(t->ka, m + 9, 16)) t->haveCtr = false;  // new key (re-paired): new counter space
                    memcpy(t->ka, m + 9, 16);
                    t->hasKey = true;
                    t->lastActiveMs = msNow();
                    if (!t->haveCtr || c > t->lastCtr) {
                        t->lastCtr = c;
                        t->haveCtr = true;
                    }
                }
            }
            break;
        case M_TAG_DEL:
            if (n >= 9) {
                Tag *t = findTag(m + 1, false);
                if (t) tagClear(t);
            }
            break;
        case M_CMD_SET:
            if (n >= 15) {
                Tag *t = findTag(m + 1, true);
                uint8_t len = m[14];
                if (t && len <= MAX_CMD && n >= 15u + len) {
                    t->cmdSeq = rd16(m + 9);
                    t->interval = rd16(m + 11);
                    t->cmdFlags = m[13];
                    t->cmdLen = len;
                    memcpy(t->cmd, m + 15, len);
                }
            }
            break;
        case M_IMG_INFO:  // an image exists; its chunks come with M_IMG_PUT, pushed or on request (E_BLOCK_NEED)
            if (n >= 11) {
                Img *im = imgCreate(rd32(m + 1), rd32(m + 5), m[9], m[10]);
                needForPending(im);
                servePending(im->id);
            }
            break;
        case M_IMG_PUT:  // imageId(4) total(4) type flags offset(4) data: one chunk (at a 1 KB boundary)
            if (n >= 15) {
                uint32_t id = rd32(m + 1), total = rd32(m + 5), off = rd32(m + 11);
                size_t dl = n - 15;
                if (total > 0x100000 || off % CHUNK || dl > CHUNK || off + dl > total) break;
                Img *im = imgCreate(id, total, m[9], m[10]);
                chunkStore(id, off / CHUNK, m + 15, dl);
                lastChunkMs = msNow();
                (void)im;
                servePending(id);
            }
            break;
        case M_IMG_DEL:
            if (n >= 5) {
                Img *im = findImg(rd32(m + 1));
                if (im) imgFree(im);
            }
            break;
        case M_JOIN_SET:
            if (n >= 10) {
                Tag *t = findTag(m + 1, true);
                if (t) {
                    t->joinMode = m[9];
                    size_t fl = n - 10;
                    JoinSlot *j = joinFind(t->mac);
                    if (j) j->len = 0;
                    if (fl > 125) HAL_LOGW(TAG, "JOIN_SET: a %u-byte frame doesn't fit a radio frame (125)", (unsigned)fl);
                    if (fl && fl <= 125 && fl <= sizeof(j->frame)) {  // 127 less the FCS
                        for (int i = 0; i < AP_JOIN_SLOTS && !j; i++)
                            if (!joinSlots[i].len) j = &joinSlots[i];
                        if (j) {
                            memcpy(j->mac, t->mac, 8);
                            memcpy(j->frame, m + 10, fl);
                            j->len = fl;
                        } else
                            linkLog("join: all %d JOIN_ACCEPT slots in use: %02x%02x waits (it is told to wait)",
                                    AP_JOIN_SLOTS, t->mac[1], t->mac[0]);
                    }
                }
            }
            break;
        case M_PING:
            if (n >= 5) linkSend(E_PONG, m + 1, 4, NULL, 0);
            break;
        case M_STATS: {  // counters since the last M_STATS, then reset
            uint8_t r[4 * 10 + 2 + 2 + 2 + 4 + 4];
            uint16_t used = 0;
            for (int i = 0; i < nChunks; i++) used += chunks[i].valid;
            memcpy(r, &st, 40);  // little-endian uint32s in the order of the struct
            wr16(r + 40, countTags());
            wr16(r + 42, maxTags);
            wr16(r + 44, used);
            wr32(r + 46, halFreeHeap());
            wr32(r + 50, linkBadFrames);  // AP fw >= 030A
            linkBadFrames = 0;
            linkSend(E_STATS, r, sizeof(r), NULL, 0);
            memset(&st, 0, sizeof(st));
            break;
        }
        case M_SCAN:
            scanHandle(m, n);
            break;
        case M_JOIN_OPEN:  // the coordinator's pairing window: 0 closed, 1 open
            if (n >= 2) joinOpen = m[1] != 0;
            break;
        case M_TX_POWER:  // dBm (int8): the radio clamps it to what it can do; E_TXPOWER reports the result
            if (n >= 2) {
                int8_t p = halRadioTxPower((int8_t)m[1]);
                HAL_LOGI(TAG, "TX power %d dBm (asked %d)", p, (int8_t)m[1]);
                linkSend(E_TXPOWER, &p, 1, NULL, 0);
            }
            break;
        case M_RF_ENABLE:  // 0: stop all RF activity now (no TX, received frames dropped), 1: resume
            if (n >= 2) {
                rfOn = m[1] != 0;
                HAL_LOGW(TAG, "RF %s by the coordinator", rfOn ? "enabled" : "DISABLED");
            }
            break;
        default:
            oepl1Handle(m, n);  // M_OEPL1_* (oepl1.c)
            break;
        case M_PACE:  // benchmark: override the tag's pacing. gapQ (0xFF = tag's), ack (0 off, 1 on, 0xFF = tag's)
            if (n >= 3) {
                paceGapQ = m[1] == 0xFF ? -1 : m[1];
                paceAck = m[2] == 0xFF ? -1 : (int8_t)m[2];
                HAL_LOGI(TAG, "pace override gapQ %d ack %d", paceGapQ, paceAck);
            }
            break;
    }
    xSemaphoreGive(lock);
}

void engineLinkDown(void) {
    // keep serving tags from the pushed state; secured frames continue until the session counter runs out
}

// ---- tag frames ----------------------------------------------------------------------------------------------------
static void jitter(int maxMs) { vTaskDelay(pdMS_TO_TICKS(1 + halRandom() % maxMs)); }

static void onJoinReq(const uint8_t *src, const struct rxItem *it, const uint8_t *pl, size_t pn) {
    uint8_t ev[10 + 32];  // 0310: 32 bytes of the JOIN_REQ (was 16): room for the model code (flags bit 2, spec/14)
    Tag *t = findTag(src, false);
    if (!joinOpen && !t) return;  // pairing window closed: a stranger gets no answer at all (the coordinator
                                  // announces the tags it expects with JOIN_SET, e.g. one moving over from OEPL1)
    memcpy(ev, src, 8);
    ev[8] = it->rssi;
    ev[9] = it->lqi;
    size_t cp = pn < 32 ? pn : 32;
    memcpy(ev + 10, pl, cp);
    linkSend(E_JOIN, ev, 10 + cp, NULL, 0);
    if (t && t->joinMode == 2) return;
    jitter(8);
    JoinSlot *js = t && t->joinMode == 1 ? joinFind(t->mac) : NULL;
    if (js) {
        radioTx(js->frame, js->len, 1, NULL);
    } else {
        uint8_t f[24];
        size_t h = header(f, src, false);
        f[h] = T_JOIN_WAIT;
        f[h + 1] = channel;
        f[h + 2] = 3;
        radioTx(f, h + 3, 1, NULL);
    }
}

static void onDiscover(const uint8_t *src, const struct rxItem *it, const uint8_t *pl, size_t pn) {
    uint8_t ev[11];
    Tag *t = findTag(src, false);
    memcpy(ev, src, 8);
    ev[8] = it->rssi;
    ev[9] = it->lqi;
    ev[10] = 0;
    if (t && t->hasKey && pn >= 4) {
        uint8_t body[8], f[64];
        memcpy(body, pl, 4);  // echo the tag's counter
        body[4] = channel;
        body[5] = it->rssi;   // how well we hear the tag: with its own reading this gives a round-trip assessment
        body[6] = it->lqi;
        uint16_t nt = countTags();
        body[7] = nt > 255 ? 255 : nt;
        jitter(10);
        size_t fl = sealFrame(f, t, T_AP_HERE, body, sizeof(body), false);
        if (fl) ev[10] = radioTx(f, fl, 1, NULL) == 0;
    }
    linkSend(E_DISCOVER, ev, sizeof(ev), NULL, 0);
}

// TLV in a CHECKIN body (after the flags byte); returns its value or NULL
static const uint8_t *checkinTlv(const uint8_t *body, size_t bn, uint8_t type, uint8_t len) {
    for (size_t o = 1; o + 2 <= bn; o += 2 + body[o + 1])
        if (body[o] == type && body[o + 1] == len && o + 2 + len <= bn) return body + o + 2;
    return NULL;
}

// answer a check-in (plain ACK when nothing is new, else a sealed REPLY) and pass it to the coordinator
static void answerCheckin(Tag *t, uint32_t ctr, const uint8_t *nonce, const struct rxItem *it, bool ivMatch,
                          const uint8_t *body, size_t bn) {
    uint8_t r[4 + 2 + 2 + 2 + MAX_CMD + 1], f[127], ev[16 + 64];
    size_t rl = 0, fl;
    uint16_t sentSeq = 0;
    if (!t->cmdLen && ivMatch) {
        // nothing new: a plain ACK whose token is the half of the CHECKIN's CCM S0 block that the MIC did not use.
        // Only a holder of Ka can produce it, and it is bound to this check-in's nonce: the tag compares 8 bytes
        // instead of decrypting and verifying a REPLY.
        uint8_t a0[16] = {1}, s0[16];
        memcpy(a0 + 1, nonce, 13);
        aesEcb(t->ka, a0, s0);
        size_t h = header(f, t->mac, false);
        f[h] = T_ACK;
        memcpy(f + h + 1, s0 + 8, 8);
        f[h + 9] = it->rssi;
        fl = h + 10;
        radioTx(f, fl, 1, NULL);
        goto report;
    }
    wr32(r, ctr);
    wr16(r + 4, t->interval);
    r[8] = it->rssi;  // our reading of this CHECKIN
    r[9] = it->lqi;
    if (t->cmdLen) {
        wr16(r + 6, t->cmdSeq);
        memcpy(r + 10, t->cmd, t->cmdLen);
        rl = 10 + t->cmdLen;
        sentSeq = t->cmdSeq;
    } else {
        wr16(r + 6, 0);
        r[10] = 0;
        rl = 11;
    }
    fl = sealFrame(f, t, T_REPLY, r, rl, false);
    if (fl && radioTx(f, fl, 1, NULL) == 0 && t->cmdLen && (t->cmdFlags & 1)) t->cmdLen = 0;  // one-shot delivered
report:
    memcpy(ev, t->mac, 8);
    wr32(ev + 8, ctr);
    ev[12] = it->rssi;
    ev[13] = it->lqi;
    wr16(ev + 14, fl ? sentSeq : 0);
    size_t cp = bn < 64 ? bn : 64;  // the body may grow (TLVs): pass it on as is
    memcpy(ev + 16, body, cp);
    linkSend(E_CHECKIN, ev, 16 + cp, NULL, 0);
}

// CHECKIN: flags, then only TLVs with something new. TLV 14 = the command carried out; TLV 02 = the interval, sent
// only when it changed: the AP remembers the last one for its ACK decision.
static void onCheckin(Tag *t, uint32_t ctr, const uint8_t *nonce, const struct rxItem *it, const uint8_t *body,
                      size_t bn) {
    if (bn < 1) return;
    const uint8_t *a = checkinTlv(body, bn, 0x14, 2);
    if (a && t->cmdLen && rd16(a) == t->cmdSeq) t->cmdLen = 0;
    const uint8_t *iv = checkinTlv(body, bn, 0x02, 2);
    if (iv) t->tagIval = rd16(iv);
    answerCheckin(t, ctr, nonce, it, t->tagIval && t->tagIval == t->interval, body, bn);
}

// BLOCK_REQ body: imageId(4) block(2) blockShift partSize burst gapQ flags mask(8)
// Serve a block whose chunks are all in the cache. Returns false if the request is malformed.
static void serveBlock(Tag *t, uint32_t ctr, const uint8_t *b, Img *im) {
    static uint8_t blockBuf[16 + 4096];  // B0 for the block MAC, then the block (under the engine lock)
    uint8_t ev[17];
    uint32_t id = rd32(b);
    uint16_t block = rd16(b + 4);
    uint8_t shift = b[6], psize = b[7], burst = b[8], gapQ = b[9], flags = b[10];
    uint64_t mask = 0;
    for (int i = 7; i >= 0; i--) mask = (mask << 8) | b[11 + i];
    bool authOnly = im->flags & IMG_FLAG_AUTH_ONLY;
    uint32_t off = (uint32_t)block << shift;
    uint32_t blen = im->total - off;
    if (blen > (1u << shift)) blen = 1u << shift;
    uint32_t nparts = (blen + psize - 1) / psize;
    uint8_t *data = blockBuf + 16;
    copyRange(im, off, blen, data);
    uint8_t bmac[16];
    if (authOnly) {
        uint8_t kmac[16];
        aesEcb(t->ka, (const uint8_t *)"OEPL2-BLOCK-MAC\0", kmac);
        wr32(blockBuf, id);
        wr16(blockBuf + 4, block);
        wr16(blockBuf + 6, blen);
        memcpy(blockBuf + 8, "OP2BLKMC", 8);
        cbcMac(kmac, blockBuf, 16 + blen, bmac);
    }
    if (paceGapQ >= 0) gapQ = paceGapQ;
    if (paceAck >= 0) flags = (flags & ~1) | paceAck;
    bool ack = flags & 1;
    uint32_t gapUs = gapQ * 250u;
    int sent = 0, retries = 0, noAck = 0;
    for (uint32_t p = 0; p < nparts && sent < burst; p++) {
        if (!(mask & (1ULL << p))) continue;
        uint8_t f[127];
        size_t fl, dl = blen - p * psize > psize ? psize : blen - p * psize;
        const uint8_t *d = data + p * psize;
        if (authOnly) {
            size_t h = header(f, t->mac, ack);
            f[h] = T_PART_AUTH;
            wr32(f + h + 1, id);
            wr16(f + h + 5, block);
            f[h + 7] = p;
            memcpy(f + h + 8, bmac, 8);
            memcpy(f + h + 16, d, dl);
            fl = h + 16 + dl;
        } else {
            uint8_t body[96];
            wr32(body, ctr);
            wr16(body + 4, block);
            body[6] = p;
            memcpy(body + 7, d, dl);
            fl = sealFrame(f, t, T_PART, body, 7 + dl, ack);
            if (!fl) break;
        }
        // after an ACKed frame the channel reads busy for a moment (the tag's ACK tail): measured, every next CCA
        // failed without this pause
        uint32_t waitUs = gapUs + (sent && ack ? 800 : 0);
        if (sent && waitUs) {
            if (waitUs >= 1000) vTaskDelay(pdMS_TO_TICKS(waitUs / 1000));
            halDelayUs(waitUs % 1000);
        }
        int used = 1;
        int r = radioTx(f, fl, 3, &used);  // CCA/coexistence failures are retried with or without ACK
        retries += used - 1;
        noAck += r != 0;                   // parts that finally did not go out (or were never ACKed)
        sent++;
    }
    st.served++;
    memcpy(ev, t->mac, 8);
    wr32(ev + 8, id);
    wr16(ev + 12, block);
    ev[14] = sent;
    ev[15] = retries;
    ev[16] = noAck;
    linkSend(E_BLOCK, ev, sizeof(ev), NULL, 0);
    // read ahead: the next block of this transfer (at least READAHEAD chunks), so the tag's next request finds it.
    // Not before the burst (030B): the chunks cannot be stored while the burst holds the engine lock, so the tag's
    // next request still found them missing, and with the burst longer than NEED_REPEAT_MS the AP asked for them a
    // second time, which overflowed the H2's USB RX ring (link_bad 106, stalls back). Storing chunks during a burst
    // would need the cache under its own lock, with servePending() run by the engine task
    uint16_t ahead = (blen + CHUNK - 1) / CHUNK;
    needChunks(im, (off + blen + CHUNK - 1) / CHUNK, ahead > READAHEAD ? ahead : READAHEAD);
}

// tell the tag we owe it this block: it keeps listening instead of asking again at once (tag fw >= 0012; older
// tags ignore the frame and simply ask again)
static void sendWait(const Tag *t, uint32_t id, uint16_t block) {
    uint8_t f[32];
    size_t h = header(f, t->mac, false);
    f[h] = T_BLOCK_WAIT;
    wr32(f + h + 1, id);
    wr16(f + h + 5, block);
    wr16(f + h + 7, WAIT_MS);
    radioTx(f, h + 9, 0, NULL);
    st.waits++;
}

// a block request with valid parameters for this image? off/len of the block in *off, *len
static bool blockGeometry(const Img *im, const uint8_t *b, uint32_t *off, uint32_t *len) {
    uint8_t shift = b[6], psize = b[7], burst = b[8];
    bool authOnly = im->flags & IMG_FLAG_AUTH_ONLY;
    if (shift < 8 || shift > 12 || psize == 0 || psize > (authOnly ? 88 : 84) || burst == 0) return false;
    uint32_t o = (uint32_t)rd16(b + 4) << shift;
    if (o >= im->total) return false;
    uint32_t l = im->total - o;
    if (l > (1u << shift)) l = 1u << shift;
    if ((l + psize - 1) / psize > 64) return false;
    *off = o;
    *len = l;
    return true;
}

// chunks arrived (or the image became known): serve the deferred requests that can be served now
static void servePending(uint32_t id) {
    uint32_t now = msNow();
    for (int i = 0; i < maxTags; i++) {
        Tag *t = &tags[i];
        if (!t->used || !t->pendMs || rd32(t->pendReq) != id) continue;
        if (now - t->pendMs > PEND_MAX_MS) {
            t->pendMs = 0;
            continue;
        }
        Img *im = findImg(id);
        uint32_t off, len;
        if (!im || !blockGeometry(im, t->pendReq, &off, &len)) continue;
        if (!haveRange(im, off, len)) continue;
        t->pendMs = 0;
        st.pendServed++;
        serveBlock(t, t->pendCtr, t->pendReq, im);
    }
}

static void needForPending(const Img *im) {
    for (int i = 0; i < maxTags; i++) {
        Tag *t = &tags[i];
        uint32_t off, len;
        if (!t->used || !t->pendMs || rd32(t->pendReq) != im->id || !blockGeometry(im, t->pendReq, &off, &len)) continue;
        needChunks(im, off / CHUNK, (off + len - 1) / CHUNK - off / CHUNK + 1);
    }
}

static void onBlockReq(Tag *t, uint32_t ctr, const uint8_t *b, size_t bn) {
    if (bn < 19) return;
    uint32_t id = rd32(b), off, len;
    uint16_t block = rd16(b + 4);
    Img *im = findImg(id);
    st.blockReqs++;
    if (im && !blockGeometry(im, b, &off, &len)) return;
    if (im && haveRange(im, off, len)) {
        im->lastUseMs = msNow();
        t->pendMs = 0;
        serveBlock(t, ctr, b, im);
        return;
    }
    // not here (yet): defer the request, fetch what is missing, and tell the tag to keep listening
    memcpy(t->pendReq, b, 19);
    t->pendCtr = ctr;
    t->pendMs = msNow();
    st.deferred++;
    if (im) {
        im->lastUseMs = msNow();
        needChunks(im, off / CHUNK, (off + len - 1) / CHUNK - off / CHUNK + 1 + READAHEAD);
    } else {
        static uint32_t lastMissId, lastMissMs;  // the coordinator answers with M_IMG_INFO and the first chunks
        if (id != lastMissId || msNow() - lastMissMs > AP_NEED_REPEAT_MS) {
            uint8_t e[12];
            memcpy(e, t->mac, 8);
            wr32(e + 8, id);
            linkSend(E_IMG_MISSING, e, sizeof(e), NULL, 0);
            lastMissId = id;
            lastMissMs = msNow();
        }
    }
    sendWait(t, id, block);
}

// identify packet: idx total data. Acknowledged with ASSOC_ACK(echoCtr, mask of parts we have, rssi), forwarded once complete
static void onAssoc(Tag *t, uint32_t ctr, const struct rxItem *it, const uint8_t *b, size_t bn) {
    uint8_t ack[7], f[64];
    if (bn < 2) return;
    uint8_t idx = b[0], total = b[1];
    size_t dl = bn - 2;
    if (!total || total > ASSOC_MAX_PARTS || idx >= total || dl > ASSOC_PART_MAX) return;
    uint32_t now = msNow();
    AssocSlot *a = assocFind(t->mac);
    if (!a) {  // a part of an identify that just completed (resent because the tag missed our ACK): all received
        for (int i = 0; i < AP_ASSOC_SLOTS; i++) {
            AssocSlot *d = &assocSlots[i];
            if (!d->used && d->doneMs && now - d->doneMs < ASSOC_DONE_MS && d->total == total && !memcmp(d->mac, t->mac, 8)) {
                wr32(ack, ctr);
                ack[4] = (1 << total) - 1;
                ack[5] = it->rssi;
                ack[6] = it->lqi;
                size_t fl = sealFrame(f, t, T_ASSOC_ACK, ack, sizeof(ack), false);
                if (fl && idx == total - 1) radioTx(f, fl, 1, NULL);
                return;
            }
        }
    }
    if (!a) {  // a free slot, or one whose identify stalled
        for (int i = 0; i < AP_ASSOC_SLOTS && !a; i++)
            if (!assocSlots[i].used || now - assocSlots[i].sinceMs > ASSOC_SLOT_MS) a = &assocSlots[i];
        if (a) {
            memcpy(a->mac, t->mac, 8);
            a->used = true;
            a->total = 0;
            a->doneMs = 0;
        }
    }
    if (a && (a->total != total || now - a->sinceMs > ASSOC_SLOT_MS)) {  // a new identify: no parts of an old one
        a->mask = 0;
        a->total = total;
        a->sinceMs = now;
    }
    if (a) {
        memcpy(a->data + idx * ASSOC_PART_MAX, b + 2, dl);
        a->len[idx] = dl;
        a->mask |= 1 << idx;
    } else {
        static uint32_t lastWarn;
        if (!lastWarn || now - lastWarn > 60000) {
            lastWarn = now;
            linkLog("identify: all %d slots busy, %02x%02x is told to send it again", AP_ASSOC_SLOTS, t->mac[1], t->mac[0]);
        }
    }
    uint8_t mask = a ? a->mask : 0;  // no slot: ASSOC_ACK with nothing received, so the tag retries (not silence)
    uint8_t all = (1 << total) - 1;
    if (idx == total - 1 || mask == all) {  // the tag waits for our answer after its last part
        wr32(ack, ctr);
        ack[4] = mask;
        ack[5] = it->rssi;
        ack[6] = it->lqi;
        size_t fl = sealFrame(f, t, T_ASSOC_ACK, ack, sizeof(ack), false);
        if (fl) radioTx(f, fl, 1, NULL);
    }
    if (a && mask == all) {
        static uint8_t blob[10 + ASSOC_MAX_PARTS * ASSOC_PART_MAX];
        size_t n = 0;
        memcpy(blob, t->mac, 8);
        for (int i = 0; i < total; i++) {
            memcpy(blob + 10 + n, a->data + i * ASSOC_PART_MAX, a->len[i]);
            n += a->len[i];
        }
        wr16(blob + 8, n);
        linkSend(E_ASSOC, blob, 10 + n, NULL, 0);
        a->used = false;
        a->doneMs = now;  // a resent part in the next second is answered "all received", not taken as a new identify
    }
}

static void handleFrame(const struct rxItem *it) {
    const uint8_t *f = it->f;
    size_t len = it->len, off;
    bool bcast;
    scanFrame(f, len, it->rssi, len >= 21 && f[1] == 0xCC && rd16(f + 3) == OEPL2_PAN && findTag(f + 13, false));
    if (!rfOn) return;
    if (len >= 18 && rd16(f + 3) == OEPL1_PAN) {  // OEPL1 tags: the separate bridge (oepl1.c)
        lastServedMs = msNow();
        if (linkFresh()) oepl1Frame(it->f, it->len, it->rssi, it->lqi, it->us);
        return;
    }
    if (len < 16 || (f[0] & ~0x20) != 0x41 || rd16(f + 3) != OEPL2_PAN) return;
    if (!linkFresh()) {  // no live coordinator: do not serve tags at all
        static int64_t lastNote;
        int64_t now = halUs();
        if (now - lastNote > 60000000) {
            HAL_LOGW(TAG, "no coordinator in the last %d s: ignoring tags", LINK_FRESH_S);
            lastNote = now;
        }
        return;
    }
    if (f[1] == 0xC8) {
        if (f[5] != 0xFF || f[6] != 0xFF) return;
        bcast = true;
        off = 15;
    } else if (f[1] == 0xCC) {
        if (len < 22) return;
        bcast = false;
        off = 21;
    } else
        return;
    const uint8_t *src = f + off - 8, *dst = f + 5;
    if (bcast || !memcmp(dst, g_apMac, 8)) lastServedMs = msNow();
    uint8_t type = f[off];
    const uint8_t *pl = f + off + 1;
    size_t pn = len - off - 1;
    if (bcast) {
        if (type == T_JOIN_REQ) onJoinReq(src, it, pl, pn);
        else if (type == T_DISCOVER) onDiscover(src, it, pl, pn);
        return;
    }
    Tag *t = findTag(src, false);
    if (memcmp(dst, g_apMac, 8)) {  // a tag talking to another AP: tell the coordinator how well we hear it
        if (t && type >= 0x40) {
            uint32_t now = msNow();
            if (now - t->lastHeardReportMs > 5000) {
                uint8_t ev[19];
                t->lastHeardReportMs = now;
                memcpy(ev, src, 8);
                ev[8] = it->rssi;
                ev[9] = it->lqi;
                ev[10] = type;
                memcpy(ev + 11, dst, 8);
                linkSend(E_HEARD, ev, sizeof(ev), NULL, 0);
            }
        }
        return;
    }
    if (type < 0x40 || pn < 4 + MIC_LEN) return;
    uint32_t ctr = rd32(pl);
    uint8_t reason = 0;
    if (!t || !t->hasKey) reason = 1;
    else if (t->haveCtr && ctr <= t->lastCtr) reason = 2;
    uint8_t body[128], nonce[13];
    size_t bn = pn - 4 - MIC_LEN;
    if (!reason) {
        memcpy(nonce, src, 8);
        wr32(nonce + 8, ctr);
        nonce[12] = KEYID_AP;
        if (!ccmOpen(t->ka, nonce, f, off + 5, pl + 4, bn, body)) reason = 3;
    }
    if (reason == 1 && !keyAskOk(src)) return;  // a key request for this tag is already on its way
    if (reason) {
        static uint32_t tokens = 2 * AUTHFAIL_PER_S, refillMs;
        uint32_t now = msNow();
        if (now - refillMs >= 1000 / AUTHFAIL_PER_S) {
            uint32_t add = (now - refillMs) / (1000 / AUTHFAIL_PER_S);
            tokens = tokens + add > 2 * AUTHFAIL_PER_S ? 2 * AUTHFAIL_PER_S : tokens + add;
            refillMs = now;
        }
        if (!tokens) return;  // a flood: the link and the engine stay free for real tags
        tokens--;
        uint8_t ev[14];
        if (reason == 1) st.keyAsk++;  // "no key": the coordinator answers with TAG_SET (key on demand)
        memcpy(ev, src, 8);
        ev[8] = type;
        wr32(ev + 9, ctr);
        ev[13] = reason;
        linkSend(E_AUTHFAIL, ev, sizeof(ev), NULL, 0);
        return;
    }
    t->lastCtr = ctr;
    t->haveCtr = true;
    t->lastActiveMs = lastTagMs = msNow();
    if (type == T_CHECKIN || type == T_BLOCK_REQ || type == T_ASSOC) t->lastHomeMs = lastTagMs | 1;  // (never 0)
    if (type == T_CHECKIN) onCheckin(t, ctr, nonce, it, body, bn);
    else if (type == T_BLOCK_REQ) onBlockReq(t, ctr, body, bn);
    else if (type == T_ASSOC) onAssoc(t, ctr, it, body, bn);
}

// ---- for scan.c
void engineLock(void) { xSemaphoreTake(lock, portMAX_DELAY); }
void engineUnlock(void) { xSemaphoreGive(lock); }
void engineAway(bool a) { away = a; }
bool engineLockQuiet(uint32_t ms) {
    for (;;) {
        bool busy = false;
        engineLock();
        for (int i = 0; i < maxTags; i++) {
            busy |= tags[i].used && tags[i].pendMs && msNow() - tags[i].pendMs <= PEND_MAX_MS;
        }
        if (!busy && (!lastServedMs || msNow() - lastServedMs >= ms)) return lastTagMs && msNow() - lastTagMs < TAGS_HERE_MS;
        engineUnlock();
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static void engineTask(void *arg) {
    (void)arg;
    static struct rxItem it;
    for (;;) {
        if (xQueueReceive(rxq, &it, portMAX_DELAY) == pdTRUE) {
            xSemaphoreTake(lock, portMAX_DELAY);
            handleFrame(&it);
            xSemaphoreGive(lock);
        }
    }
}

void engineInit(void) {
    lock = xSemaphoreCreateMutex();
    oepl1Reserve();  // first: a 4 KB block found no room later (fragmented heap on an EFR32MG21)
    assocSlots = calloc(AP_ASSOC_SLOTS, sizeof(AssocSlot));
    joinSlots = calloc(AP_JOIN_SLOTS, sizeof(JoinSlot));
    if (!assocSlots || !joinSlots) halRestart();  // at boot, with the whole heap free: cannot happen
    // tables sized from what is free, keeping room for the radio, link and crypto buffers
    {
        // the full reserve also while new firmware is on trial (its trial task's stack comes out of it): on an EFR32MG21
        // the old "AP_HEAP_RESERVE - otaTrialMemory()" left too little heap for the link, so no session came and every
        // update rolled back. The tables are a little smaller until the next restart, that's all
        size_t freeB = halFreeHeap(), reserve = AP_HEAP_RESERVE;
        size_t avail = freeB > reserve ? freeB - reserve : 0;
        nChunks = avail / 2 / (CHUNK + sizeof(Chunk));
        if (nChunks > AP_MAX_CHUNKS) nChunks = AP_MAX_CHUNKS;
        if (nChunks < 8) nChunks = 8;
        chunks = calloc(nChunks, sizeof(Chunk));
        for (int i = 0; i < nChunks; i++)
            if (!(chunks[i].data = malloc(CHUNK))) {
                nChunks = i;
                break;
            }
        avail = halFreeHeap() > reserve ? halFreeHeap() - reserve : 0;
        maxTags = avail * 3 / 4 / sizeof(Tag);  // the rest stays free (assoc buffers, join frames, link)
        if (maxTags > AP_MAX_TAGS) maxTags = AP_MAX_TAGS;
        if (maxTags < 16) maxTags = 16;
        tags = calloc(maxTags, sizeof(Tag));
        HAL_LOGI(TAG, "tag table %d x %u bytes, chunk cache %d KB, %u bytes free", maxTags, (unsigned)sizeof(Tag),
                 nChunks, (unsigned)halFreeHeap());
    }
    rxq = xQueueCreate(AP_RX_QUEUE, sizeof(struct rxItem));
    halRadioInit(g_apMac, channel);  // up at once: the first session sets the coordinator's channel and TX power
}

void engineStart(void) {
    oepl1Init();
    xTaskCreate(engineTask, "engine", HAL_STACK(6144), NULL, 12, NULL);
}

// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
// Settings that survive restarts and updates: two flash pages written in turn, the newest valid one counts
#include <string.h>

#include "ap.h"
#include "em_msc.h"
#include "layout.h"

#define CFG_MAGIC 0x32474643u  // "CFG2"
typedef struct {
    uint32_t magic, seq;
    ApCfg c;
    uint8_t pad[(4 - sizeof(ApCfg) % 4) % 4];
    uint8_t sum[32];  // SHA-256 of everything before it
} CfgRec;
_Static_assert(sizeof(CfgRec) % 4 == 0, "flash words");
void sha256(const uint8_t *m, size_t n, uint8_t out[32]);

static const CfgRec *cfgNewest(void) {
    const CfgRec *best = NULL;
    for (int i = 0; i < 2; i++) {
        const CfgRec *r = (const CfgRec *)(i ? CFG_B_ADDR : CFG_A_ADDR);
        uint8_t d[32];
        if (r->magic != CFG_MAGIC) continue;
        sha256((const uint8_t *)r, offsetof(CfgRec, sum), d);
        if (!memcmp(d, r->sum, 32) && (!best || (int32_t)(r->seq - best->seq) > 0)) best = r;
    }
    return best;
}

void halCfgLoad(ApCfg *c) {
    const CfgRec *r = cfgNewest();
    memset(c, 0, sizeof(*c));
    if (r) *c = r->c;
    c->name[sizeof(c->name) - 1] = 0;
}

bool halCfgSave(const ApCfg *c) {
    const CfgRec *r = cfgNewest();
    uint32_t to = r == (const CfgRec *)CFG_A_ADDR ? CFG_B_ADDR : CFG_A_ADDR;
    CfgRec n;
    if (r && !memcmp(&r->c, c, sizeof(*c))) return true;
    memset(&n, 0, sizeof(n));
    n.magic = CFG_MAGIC;
    n.seq = r ? r->seq + 1 : 1;
    n.c = *c;
    sha256((const uint8_t *)&n, offsetof(CfgRec, sum), n.sum);
    return MSC_ErasePage((uint32_t *)to) == mscReturnOk && MSC_WriteWord((uint32_t *)to, &n, sizeof(n)) == mscReturnOk &&
           !memcmp((const void *)to, &n, sizeof(n));
}

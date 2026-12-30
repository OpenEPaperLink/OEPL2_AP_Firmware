// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2026 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
// The core as a Linux process: hostap <tcp port> <udp radio port> <settings file> [seconds since power-on]
// Link: TCP on 127.0.0.1, one client, as a UART behind a TCP bridge (not USB). Radio: UDP datagrams, each "rssi(int8)
// lqi frame-without-FCS"; the AP's frames go to everybody it has heard from as "0 0 frame".
#include <arpa/inet.h>
#include <malloc.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <time.h>
#include <unistd.h>

#include "ap.h"

static int srv = -1, cli = -1, rad = -1;
static const char *cfgPath;
static int64_t t0;
static struct sockaddr_in peers[32];
static int nPeers;
static pthread_mutex_t peerLock = PTHREAD_MUTEX_INITIALIZER;
static int8_t txp = 10;

static int64_t mono(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000LL + t.tv_nsec / 1000;
}
int64_t halUs(void) { return mono() - t0; }
void halDelayUs(uint32_t us) { usleep(us); }
void halRandomBytes(void *p, size_t n) {
    if (getrandom(p, n, 0) != (ssize_t)n) abort();
}
uint32_t halRandom(void) {
    uint32_t r;
    halRandomBytes(&r, 4);
    return r;
}
size_t halFreeHeap(void) {  // pretend to be a small chip
    size_t used = mallinfo2().uordblks, all = 400 * 1024;
    return used < all ? all - used : 0;
}
void halRestart(void) { _exit(42); }

#ifndef EFR32_FLASH
void halCfgLoad(ApCfg *c) {
    FILE *f = fopen(cfgPath, "rb");
    memset(c, 0, sizeof(*c));
    if (f) {
        if (fread(c, sizeof(*c), 1, f) != 1) memset(c, 0, sizeof(*c));
        fclose(f);
    }
}
bool halCfgSave(const ApCfg *c) {
    FILE *f = fopen(cfgPath, "wb");
    if (!f) return false;
    bool ok = fwrite(c, sizeof(*c), 1, f) == 1;
    return fclose(f) == 0 && ok;
}
#endif

static void radioTask(void *arg) {
    uint8_t b[256];
    (void)arg;
    for (;;) {
        struct sockaddr_in a;
        socklen_t al = sizeof(a);
        ssize_t n = recvfrom(rad, b, sizeof(b), 0, (struct sockaddr *)&a, &al);
        if (n < 5) continue;
        pthread_mutex_lock(&peerLock);
        int i = 0;
        while (i < nPeers && peers[i].sin_port != a.sin_port) i++;
        if (i == nPeers && nPeers < 32) peers[nPeers++] = a;
        pthread_mutex_unlock(&peerLock);
        engineRxIsr(b + 2, n - 2, (int8_t)b[0], b[1], halUs());
    }
}
int halRadioTx(const uint8_t *f, size_t len, bool cca) {
    uint8_t b[130] = {0, 0};
    (void)cca;
    if (len > 125) abort();
    memcpy(b + 2, f, len);
    usleep((len + 8) * 32);  // airtime at 250 kbit/s
    pthread_mutex_lock(&peerLock);
    for (int i = 0; i < nPeers; i++) sendto(rad, b, len + 2, 0, (struct sockaddr *)&peers[i], sizeof(peers[i]));
    pthread_mutex_unlock(&peerLock);
    return HAL_TX_OK;
}
static uint8_t tuned;
void halRadioReceive(void) {}
int8_t halRadioEnergy(void) {  // channel 20: half the time -50, the others quiet
    static int n;
    usleep(128);
    return tuned == 20 && n++ % 2 ? -50 : -97;
}
void halRadioChannel(uint8_t c) {
    tuned = c;
    fprintf(stderr, "I radio: channel %u\n", c);
}
int8_t halRadioTxPowerGet(void) { return txp; }
int8_t halRadioTxPower(int8_t d) { return txp = d > 20 ? 20 : d < -20 ? -20 : d; }
void halRadioInit(uint8_t mac[8], uint8_t channel) {
    static const uint8_t m[8] = {0x01, 0x00, 0x00, 0xFE, 0xFF, 0x57, 0xB4, 0x14};
    (void)channel;
    memcpy(mac, m, 8);
    xTaskCreate(radioTask, "radio", 0, NULL, 0, NULL);
}

static void linkWrite(const uint8_t *p, size_t n) {
    if (cli >= 0 && send(cli, p, n, MSG_NOSIGNAL) < 0) {}
}
const HalLinkPort halLinkPorts[AP_LINK_PORTS] = {{"UART", false, linkWrite}};
static void linkTask(void *arg) {
    uint8_t b[256];
    (void)arg;
    for (;;) {
        int c = accept(srv, NULL, NULL);
        cli = c;
        for (ssize_t n; (n = recv(c, b, sizeof(b), 0)) > 0;) linkRx(0, b, n);
        cli = -1;
        close(c);
    }
}
void halLinkInit(void) {}
void halLinkStart(void) { xTaskCreate(linkTask, "link", 0, NULL, 0, NULL); }

#ifdef EFR32_FLASH
// Settings and updates by the EFR32 platform's own code (settings.c, ota_efr32.c, stage2/update.c), on a file mapped
// where that chip has its flash. A restart ends the process with code 42; the test starts it again
#include <fcntl.h>
#include <sys/mman.h>

#include "em_msc.h"
#include "update.h"
static void flashOpen(void) {
    int f = open(cfgPath, O_RDWR | O_CREAT, 0600);
    bool fresh = lseek(f, 0, SEEK_END) == 0;
    if (ftruncate(f, FLASH_BYTES)) abort();
    void *want = (void *)(uintptr_t)FLASH_START;
    if (mmap(want, FLASH_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, f, 0) != want) abort();
    if (fresh) memset(want, 0xFF, FLASH_BYTES);
}
MSC_Status_TypeDef MSC_ErasePage(uint32_t *p) {
    if ((uintptr_t)p % PAGE_SIZE || (uintptr_t)p < NEW_ADDR) abort();  // the application never touches what runs
    memset(p, 0xFF, PAGE_SIZE);
    return mscReturnOk;
}
static int words(uint32_t *p, const void *d, uint32_t n) {
    if (((uintptr_t)p | n) & 3) abort();
    for (uint32_t i = 0; i < n; i += 4) {
        uint32_t v;
        memcpy(&v, (const uint8_t *)d + i, 4);
        if (p[i / 4] != 0xFFFFFFFF && v != 0) abort();  // flash only clears bits
        p[i / 4] &= v;
    }
    return 0;
}
MSC_Status_TypeDef MSC_WriteWord(uint32_t *p, const void *d, uint32_t n) {
    if ((uintptr_t)p < NEW_ADDR) abort();
    return words(p, d, n);
}
const uint8_t *flAt(uint32_t a) { return (const uint8_t *)(uintptr_t)a; }
bool flErase(uint32_t a) {
    memset((void *)(uintptr_t)a, 0xFF, PAGE_SIZE);
    return true;
}
bool flWrite(uint32_t a, const void *d, size_t n) { return !words((uint32_t *)(uintptr_t)a, d, n); }
#else
// no update storage
bool halOtaOnTrial(void) { return false; }
void halOtaConfirm(void) {}
int halOtaBegin(uint32_t size, char *msg, size_t mn) {
    (void)size;
    snprintf(msg, mn, "no update storage");
    return 2;
}
int halOtaCheckHead(const uint8_t *d, size_t n, char *msg, size_t mn) { (void)d, (void)n, (void)msg, (void)mn; return 3; }
bool halOtaWrite(uint32_t off, const uint8_t *d, size_t n) { (void)off, (void)d, (void)n; return false; }
bool halOtaRead(uint32_t off, uint8_t *d, size_t n) { (void)off, (void)d, (void)n; return false; }
int halOtaEnd(char *msg, size_t mn) { (void)msg, (void)mn; return 2; }
void halOtaAbort(void) {}
#endif

int main(int argc, char **argv) {
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int one = 1;
    if (argc < 4) return 2;
    signal(SIGPIPE, SIG_IGN);
    cfgPath = argv[3];
    t0 = mono() - (argc > 4 ? atoll(argv[4]) * 1000000 : 0);
#ifdef EFR32_FLASH  // before anything can connect: as on the chip, where stage2 runs first
    flashOpen();
    fprintf(stderr, "I stage2: %d\n", upRun());
#endif
    srv = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    a.sin_port = htons(atoi(argv[1]));
    if (bind(srv, (struct sockaddr *)&a, sizeof(a)) || listen(srv, 4)) return 3;
    rad = socket(AF_INET, SOCK_DGRAM, 0);
    a.sin_port = htons(atoi(argv[2]));
    if (bind(rad, (struct sockaddr *)&a, sizeof(a))) return 4;
    apStart();
    for (;;) pause();
}

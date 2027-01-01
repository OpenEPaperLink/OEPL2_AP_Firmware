// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2027 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#include <Preferences.h>
#include <esp_mac.h>
#include <esp_ota_ops.h>
#include <stdarg.h>

#include "bridge.h"

// In the image for coordinators (and people) to find: which firmware, board and version this is
extern "C" const char bridgeMarker[] __attribute__((used)) = BRIDGE_MARKER;

// Going back when this firmware can't start. The OEPL1 bootloader doesn't roll an update back by itself (seen on
// the yellow AP: a crash at start looped), so this firmware does it: every start after a crash, before it has run
// for 30 s, counts in NVS, and the third in a row switches the boot partition back to the other firmware (the
// OEPL1 one it was installed from) if that one is a valid image. The bootloader's own rollback is asked for as well.
bool verifyRollbackLater() { return true; }
static bool markedValid = false;
static const int FAILED_STARTS_MAX = 3;

static void failedStartGuard() {
    // only a start after a crash counts (a power cut or a restart by hand starts the count again)
    esp_reset_reason_t r = esp_reset_reason();
    bool crashed = r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT;
    Preferences p;
    p.begin("oepl2br", false);
    int n = crashed ? p.getInt("badstarts", 0) + 1 : 0;
    p.putInt("badstarts", n);
    p.end();
    if (n < FAILED_STARTS_MAX) return;
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    esp_app_desc_t d;
    if (other && esp_ota_get_partition_description(other, &d) == ESP_OK) {
        Serial.printf("%d failed starts in a row: back to %s (%s) in %s\n", n, d.project_name, d.version, other->label);
        p.begin("oepl2br", false);
        p.putInt("badstarts", 0);
        p.end();
        esp_ota_set_boot_partition(other);
        delay(100);
        ESP.restart();
    }
}

String macString() {
    uint8_t m[6];
    esp_read_mac(m, ESP_MAC_WIFI_STA);
    char s[18];
    snprintf(s, sizeof s, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
    return s;
}

String deviceName() {
    uint8_t m[6];
    esp_read_mac(m, ESP_MAC_WIFI_STA);
    char s[20];
    snprintf(s, sizeof s, "OEPL2-AP-%02X%02X", m[4], m[5]);
    return s;
}

uint32_t upSeconds() { return millis() / 1000; }

void logLine(const char *fmt, ...) {
    char buf[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    Serial.printf("[%6lu] %s\n", (unsigned long)millis() / 1000, buf);
}

void setup() {
    Serial.begin(115200);
    logLine("%s starting (%s)", bridgeMarker, macString().c_str());
    failedStartGuard();
    sideLock = xSemaphoreCreateMutex();  // before any task: the display reads the side channel's state under it
    ledSet(0, 0, 24);
    displayBegin();
    netBegin();
    c6Begin();
    linkBegin();
    sideBegin();
    webBegin();
}

void loop() {
    netLoop();
    webLoop();
    c6Loop();
    if (!markedValid && millis() > 30000) {
        esp_ota_mark_app_valid_cancel_rollback();
        Preferences p;
        p.begin("oepl2br", false);
        p.putInt("badstarts", 0);
        p.end();
        markedValid = true;
        logLine("running for 30 s: this firmware stays");
    }
    delay(2);
}

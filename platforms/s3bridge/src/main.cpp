// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2027 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
#include <esp_ota_ops.h>
#include <esp_mac.h>
#include <stdarg.h>

#include "bridge.h"

// In the image for coordinators (and people) to find: which firmware, board and version this is
extern "C" const char bridgeMarker[] __attribute__((used)) = BRIDGE_MARKER;

// The OEPL1 bootloader rolls an update back unless the new firmware says it works: this one says so once it has
// run for a while with its web page up (see loop()). A firmware that crashes before that goes back to OEPL1.
bool verifyRollbackLater() { return true; }
static bool markedValid = false;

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
        markedValid = true;
        logLine("running for 30 s: this firmware stays");
    }
    delay(2);
}

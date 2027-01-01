// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2027 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
//
// The 320x172 LCD: drawn into a sprite (in PSRAM) and pushed whole, when something changed and every few seconds.
// What it shows comes from this firmware (WiFi, address, the C6, the link) and from the side channel (the AP's
// name, channel and tags, as the coordinator sees them).
#include <TFT_eSPI.h>
#include <WiFi.h>

#include "bridge.h"

static TFT_eSPI tft;
static TFT_eSprite spr(&tft);
static volatile bool kick = true;
static bool haveSprite = false;

// the coordinator's colours (static/css/app.css), in RGB565
#define C_BG 0x08C5      // #0d1a2e, the navigation bar
#define C_PANEL 0x1989   // #18304f
#define C_INK 0xCE9C     // #c8d3e6
#define C_MUTED 0x7C54   // #7d8ba3
#define C_BLUE 0x1BFA    // #1c7ed6
#define C_OK 0x2CE8      // #2f9e44
#define C_FAIR 0xE580    // #e0b000
#define C_BAD 0xE186     // #e03131

void displayKick() { kick = true; }

void ledSet(uint8_t r, uint8_t g, uint8_t b) {
#ifdef RGB_LED
    neopixelWrite(RGB_LED, r, g, b);
#endif
}

static uint16_t tagColour(const String &s) {
    if (s == "online") return C_OK;
    if (s == "late" || s == "refreshing" || s == "busy") return C_FAIR;
    if (s == "offline") return C_BAD;
    return C_MUTED;
}

static void bars(int x, int y, int rssi) {
    int n = rssi == 0 ? 0 : rssi > -55 ? 4 : rssi > -65 ? 3 : rssi > -75 ? 2 : 1;
    for (int i = 0; i < 4; i++) {
        int h = 4 + i * 3;
        spr.fillRect(x + i * 5, y + 13 - h, 3, h, i < n ? C_INK : C_PANEL);
    }
}

static void header(const String &title, uint16_t pill, const String &pillText) {
    spr.fillRect(0, 0, 320, 28, C_PANEL);
    spr.setTextDatum(ML_DATUM);
    spr.setTextColor(C_INK, C_PANEL);
    spr.drawString(title, 8, 14, 4);
    int w = spr.textWidth(pillText, 2) + 16;
    spr.fillRoundRect(320 - w - 6, 6, w, 17, 8, pill);
    spr.setTextColor(TFT_WHITE, pill);
    spr.setTextDatum(MC_DATUM);
    spr.drawString(pillText, 320 - 6 - w / 2, 15, 2);
}

static void drawSetup() {
    header("Setup", C_BLUE, "hotspot");
    spr.setTextDatum(TL_DATUM);
    spr.setTextColor(C_MUTED, C_BG);
    spr.drawString("1. Join this WiFi network:", 10, 38, 2);
    spr.setTextColor(TFT_WHITE, C_BG);
    spr.drawString(net.apName, 24, 56, 4);
    spr.setTextColor(C_MUTED, C_BG);
    spr.drawString("2. Open in a browser:", 10, 88, 2);
    spr.setTextColor(TFT_WHITE, C_BG);
    spr.drawString("http://" + WiFi.softAPIP().toString(), 24, 106, 4);
    spr.setTextColor(C_MUTED, C_BG);
    String s = net.ssid.length() ? "Saved network " + net.ssid + ": not reachable" : String("No WiFi network saved yet");
    if (net.mode == NET_CONNECTED) s = "Connected to " + net.ssid + " as " + net.ip;
    spr.drawString(s, 10, 146, 2);
}

static void drawFlashing() {
    header("OEPL2 AP", 0x801F, "radio");
    spr.setTextDatum(TL_DATUM);
    spr.setTextColor(TFT_WHITE, C_BG);
    spr.drawString("Writing OEPL2 to the radio", 10, 44, 4);
    spr.setTextColor(C_MUTED, C_BG);
    spr.drawString("ESP32-C6, OEPL2 AP " + c6ImageVersion() + ". Keep the power on.", 10, 76, 2);
    spr.drawRoundRect(10, 104, 300, 22, 6, C_INK);
    int w = 296 * c6.flashPercent / 100;
    if (w > 0) spr.fillRoundRect(12, 106, w, 18, 5, C_BLUE);
    spr.setTextDatum(MC_DATUM);
    spr.setTextColor(TFT_WHITE);
    spr.drawString(String(c6.flashPercent) + "%", 160, 115, 2);
    spr.setTextDatum(TL_DATUM);
    spr.setTextColor(C_MUTED, C_BG);
    spr.drawString(c6.flashMsg, 10, 140, 2);
}

static void drawStatus() {
    xSemaphoreTake(sideLock, portMAX_DELAY);
    bool coord = side.connected && millis() - side.lastMs < 90000;
    String title = side.name.length() ? side.name : String("OEPL2 AP");
    uint16_t pill;
    String pillText;
    if (c6.state == C6_FAILED) { pill = C_BAD; pillText = "radio failed"; }
    else if (c6.state != C6_RUNNING) { pill = C_FAIR; pillText = "radio starting"; }
    else if (!lnk.connected) { pill = C_FAIR; pillText = "no coordinator"; }
    else if (side.status.length()) { pill = side.status == "online" ? C_OK : C_FAIR; pillText = side.status; }
    else { pill = C_OK; pillText = "linked"; }
    header(title, pill, pillText);

    // WiFi and address
    spr.setTextDatum(TL_DATUM);
    spr.setTextColor(C_INK, C_BG);
    if (net.mode == NET_CONNECTED) {
        bars(8, 34, net.rssi);
        spr.drawString(net.ssid, 32, 34, 2);
        spr.setTextDatum(TR_DATUM);
        spr.drawString(net.ip, 312, 34, 2);
    } else {
        spr.setTextColor(C_FAIR, C_BG);
        spr.drawString("WiFi: joining " + net.ssid + "...", 8, 34, 2);
    }

    // channel and tags
    int ch = side.channel > 0 ? side.channel : c6.channel;
    spr.setTextDatum(TL_DATUM);
    spr.setTextColor(C_MUTED, C_BG);
    spr.drawString("CHANNEL", 10, 56, 1);
    spr.drawString("TAGS", 100, 56, 1);
    spr.setTextColor(TFT_WHITE, C_BG);
    spr.drawString(ch > 0 ? String(ch) : String("-"), 10, 66, 4);
    if (coord) {
        spr.drawString(String(side.tagsOnline), 100, 66, 4);
        int w = spr.textWidth(String(side.tagsOnline), 4);
        spr.setTextColor(C_MUTED, C_BG);
        spr.drawString("/ " + String(side.tagsTotal) + " online", 104 + w, 74, 2);
    } else {
        spr.setTextColor(C_MUTED, C_BG);
        spr.drawString("-", 100, 66, 4);
    }

    // the tags, as many as fit
    int y = 98;
    if (coord && side.nTags) {
        for (int i = 0; i < side.nTags && y < 150; i++, y += 16) {
            const SideTag &t = side.tags[i];
            spr.fillCircle(14, y + 7, 4, tagColour(t.status));
            spr.setTextDatum(TL_DATUM);
            spr.setTextColor(C_INK, C_BG);
            String n = t.name.length() ? t.name : t.mac;
            if (n.length() > 30) n = n.substring(0, 30);
            spr.drawString(n, 26, y, 2);
            spr.setTextDatum(TR_DATUM);
            spr.setTextColor(C_MUTED, C_BG);
            spr.drawString(t.rssi ? String(t.rssi) + " dBm" : t.status, 312, y, 2);
        }
    } else {
        spr.setTextDatum(TL_DATUM);
        spr.setTextColor(C_MUTED, C_BG);
        spr.drawString(coord ? "No tags on this AP yet"
                             : lnk.connected ? "Coordinator linked; waiting for its details" : "Waiting for the coordinator",
                       10, 100, 2);
        spr.drawString("Link: TCP " + String(LINK_PORT) + "   Display: TCP " + String(SIDE_PORT), 10, 118, 2);
    }

    // footer
    spr.drawFastHLine(0, 154, 320, C_PANEL);
    spr.setTextDatum(TL_DATUM);
    spr.setTextColor(C_MUTED, C_BG);
    String f = "C6 " + (c6.version.length() ? c6.version : String("?")) + "  S3 " BRIDGE_VERSION_STR;
    if (coord && side.coordinator.length()) f += "  " + side.coordinator;
    spr.drawString(f, 8, 158, 1);
    xSemaphoreGive(sideLock);
}

static void displayTask(void *) {
    uint32_t last = 0;
    for (;;) {
        if (kick || millis() - last > 5000) {
            kick = false;
            last = millis();
            if (haveSprite) {
                spr.fillSprite(C_BG);
                if (c6.state == C6_FLASHING) drawFlashing();
                else if (net.apActive && net.mode != NET_CONNECTED) drawSetup();
                else drawStatus();
                spr.pushSprite(0, 0);
            }
            // the LED: blue in setup, purple while the radio is written, green when linked, amber otherwise
            if (c6.state == C6_FLASHING) ledSet(20, 0, 20);
            else if (net.apActive && net.mode != NET_CONNECTED) ledSet(0, 0, 30);
            else if (c6.state == C6_FAILED) ledSet(40, 0, 0);
            else if (lnk.connected && c6.state == C6_RUNNING) ledSet(0, 18, 0);
            else ledSet(24, 12, 0);
        }
        vTaskDelay(100);
    }
}

void displayBegin() {
    pinMode(YELLOW_SENSE, INPUT_PULLDOWN);
    delay(50);
    bool sense = digitalRead(YELLOW_SENSE) == HIGH;  // which way round the panel is fitted (as OEPL1 reads it)
    pinMode(TFT_BACKLIGHT, OUTPUT);
    digitalWrite(TFT_BACKLIGHT, LOW);
    tft.init();
    tft.setRotation(sense ? 1 : 3);
    tft.fillScreen(C_BG);
    ledcSetup(1, 5000, 8);
    ledcAttachPin(TFT_BACKLIGHT, 1);
    ledcWrite(1, 160);
    spr.setColorDepth(16);
    haveSprite = spr.createSprite(320, 172) != nullptr;
    if (!haveSprite) logLine("display: no memory for the sprite");
    xTaskCreatePinnedToCore(displayTask, "display", 6144, NULL, 2, NULL, 0);
}

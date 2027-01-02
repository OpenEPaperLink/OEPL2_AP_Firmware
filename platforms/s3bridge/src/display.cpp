// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2027 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
//
// The LCD, where the board has one (HAS_TFT): drawn into a sprite (in PSRAM) and pushed whole, when something
// changed and every few seconds. Two layouts: 320x172 (the yellow AP) and 160x80 (the Mini AP v4). What it shows
// comes from this firmware (WiFi, address, the C6, the link) and from the side channel (the AP's name, channel and
// tags, as the coordinator sees them). And the LED: an RGB one (RGB_LED) in colours, or a plain one (PLAIN_LED) in
// blink patterns.
#include <WiFi.h>

#include "bridge.h"

static volatile bool kick = true;

void displayKick() { kick = true; }

// what the LED says, from the state (the same on every board)
enum { LS_SETUP, LS_FLASHING, LS_FAILED, LS_LINKED, LS_WAITING };
static int ledState() {
    if (c6.state == C6_FLASHING) return LS_FLASHING;
    if (net.apActive && net.mode != NET_CONNECTED) return LS_SETUP;
    if (c6.state == C6_FAILED) return LS_FAILED;
    if (lnk.connected && c6.state == C6_RUNNING) return LS_LINKED;
    return LS_WAITING;
}

void ledSet(uint8_t r, uint8_t g, uint8_t b) {
#ifdef RGB_LED
    neopixelWrite(RGB_LED, r, g, b);
#elif defined(PLAIN_LED)
    ledcWrite(2, r > g ? (r > b ? r : b) : (g > b ? g : b));  // (a plain LED: as bright as the brightest colour)
#endif
}

// called every 100 ms. RGB: blue in setup, purple while the radio is written, red when it failed, green when
// linked, amber otherwise. Plain: slow blink in setup, fast blink while writing, double blink when it failed, dim
// steady when linked, a short flash every 3 s otherwise
static void ledUpdate() {
    int s = ledState();
#ifdef RGB_LED
    static const uint8_t rgb[][3] = {{0, 0, 30}, {20, 0, 20}, {40, 0, 0}, {0, 18, 0}, {24, 12, 0}};
    ledSet(rgb[s][0], rgb[s][1], rgb[s][2]);
#elif defined(PLAIN_LED)
    uint32_t t = millis();
    bool on = s == LS_SETUP ? t % 1000 < 500 : s == LS_FLASHING ? t % 200 < 100
            : s == LS_FAILED ? (t % 1500 < 100 || (t % 1500 > 250 && t % 1500 < 350))
            : s == LS_LINKED ? true : t % 3000 < 100;
    ledcWrite(2, on ? (s == LS_LINKED ? 12 : 60) : 0);
#endif
}

static void ledBegin() {
#ifdef PLAIN_LED
    ledcSetup(2, 5000, 8);
    ledcAttachPin(PLAIN_LED, 2);
#endif
}

#ifdef HAS_TFT
#include <TFT_eSPI.h>

static TFT_eSPI tft;
static TFT_eSprite spr(&tft);
static bool haveSprite = false;
// the panel in landscape
#define DISP_W TFT_HEIGHT
#define DISP_H TFT_WIDTH
#define SMALL (DISP_W < 320)

// the coordinator's colours (static/css/app.css), in RGB565
#define C_BG 0x08C5      // #0d1a2e, the navigation bar
#define C_PANEL 0x1989   // #18304f
#define C_INK 0xCE9C     // #c8d3e6
#define C_MUTED 0x7C54   // #7d8ba3
#define C_BLUE 0x1BFA    // #1c7ed6
#define C_OK 0x2CE8      // #2f9e44
#define C_FAIR 0xE580    // #e0b000
#define C_BAD 0xE186     // #e03131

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

// ---- the 160x80 layout (Mini AP v4): the same things, fewer words
static void headerSmall(const String &title, uint16_t dot) {
    spr.fillRect(0, 0, 160, 16, C_PANEL);
    spr.setTextDatum(ML_DATUM);
    spr.setTextColor(C_INK, C_PANEL);
    String t = title.length() > 16 ? title.substring(0, 16) : title;
    spr.drawString(t, 4, 8, 2);
    spr.fillCircle(152, 8, 4, dot);
}

static void drawSetupSmall() {
    headerSmall("Setup", C_BLUE);
    spr.setTextDatum(TL_DATUM);
    spr.setTextColor(C_MUTED, C_BG);
    spr.drawString("Join this WiFi:", 4, 20, 1);
    spr.setTextColor(TFT_WHITE, C_BG);
    spr.drawString(net.apName, 4, 30, 2);
    spr.setTextColor(C_MUTED, C_BG);
    spr.drawString("then open:", 4, 50, 1);
    spr.setTextColor(TFT_WHITE, C_BG);
    spr.drawString(WiFi.softAPIP().toString(), 4, 60, 2);
}

static void drawFlashingSmall() {
    headerSmall("Radio", 0x801F);
    spr.setTextDatum(TL_DATUM);
    spr.setTextColor(TFT_WHITE, C_BG);
    spr.drawString("Writing OEPL2 AP " + c6ImageVersion(), 4, 22, 1);
    spr.drawRoundRect(4, 36, 152, 14, 4, C_INK);
    int w = 148 * c6.flashPercent / 100;
    if (w > 0) spr.fillRoundRect(6, 38, w, 10, 3, C_BLUE);
    spr.setTextDatum(MC_DATUM);
    spr.drawString(String(c6.flashPercent) + "%", 80, 43, 1);
    spr.setTextDatum(TL_DATUM);
    spr.setTextColor(C_MUTED, C_BG);
    spr.drawString("Keep the power on", 4, 60, 1);
}

static void drawStatusSmall() {
    xSemaphoreTake(sideLock, portMAX_DELAY);
    bool coord = side.connected && millis() - side.lastMs < 90000;
    uint16_t dot = c6.state == C6_FAILED ? C_BAD : c6.state != C6_RUNNING || !lnk.connected ? C_FAIR
                 : side.status.length() && side.status != "online" ? C_FAIR : C_OK;
    headerSmall(side.name.length() ? side.name : String("OEPL2 AP"), dot);
    spr.setTextDatum(TL_DATUM);
    if (net.mode == NET_CONNECTED) {
        bars(2, 18, net.rssi);
        spr.setTextColor(C_INK, C_BG);
        String ss = net.ssid.length() > 20 ? net.ssid.substring(0, 20) : net.ssid;
        spr.drawString(ss, 22, 20, 1);
        spr.drawString(net.ip, 22, 30, 1);
    } else {
        spr.setTextColor(C_FAIR, C_BG);
        spr.drawString("WiFi: joining...", 4, 22, 1);
    }
    int ch = side.channel > 0 ? side.channel : c6.channel;
    spr.setTextColor(C_MUTED, C_BG);
    spr.drawString("CH", 4, 44, 1);
    spr.drawString("TAGS", 60, 44, 1);
    spr.setTextColor(TFT_WHITE, C_BG);
    spr.drawString(ch > 0 ? String(ch) : String("-"), 20, 40, 2);
    if (coord) {
        spr.drawString(String(side.tagsOnline), 88, 40, 2);
        spr.setTextColor(C_MUTED, C_BG);
        spr.drawString("/" + String(side.tagsTotal), 88 + spr.textWidth(String(side.tagsOnline), 2) + 2, 44, 1);
    } else {
        spr.drawString("-", 88, 40, 2);
    }
    spr.setTextColor(C_MUTED, C_BG);
    String f = !lnk.connected ? String("no coordinator") : c6.state != C6_RUNNING ? String("radio starting")
             : "C6 " + (c6.version.length() ? c6.version : String("?")) + "  S3 " BRIDGE_VERSION_STR;
    spr.drawString(f, 4, 66, 1);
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
                int s = ledState();
                if (SMALL) {
                    if (s == LS_FLASHING) drawFlashingSmall();
                    else if (s == LS_SETUP) drawSetupSmall();
                    else drawStatusSmall();
                } else {
                    if (s == LS_FLASHING) drawFlashing();
                    else if (s == LS_SETUP) drawSetup();
                    else drawStatus();
                }
                spr.pushSprite(0, 0);
            }
        }
        ledUpdate();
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
#ifdef TFT_BACKLIGHT_INVERTED  // (the Mini AP v4's 160x80 panel: low is bright, as OEPL1 drives it)
    GPIO.func_out_sel_cfg[TFT_BACKLIGHT].inv_sel = 1;
#endif
    ledcWrite(1, 160);
    spr.setColorDepth(16);
    haveSprite = spr.createSprite(DISP_W, DISP_H) != nullptr;
    if (!haveSprite) logLine("display: no memory for the sprite");
    ledBegin();
    xTaskCreatePinnedToCore(displayTask, "display", 6144, NULL, 2, NULL, 0);
}

#else  // no display: only the LED

static void displayTask(void *) {
    for (;;) {
        ledUpdate();
        vTaskDelay(100);
    }
}

void displayBegin() {
    ledBegin();
    xTaskCreatePinnedToCore(displayTask, "display", 3072, NULL, 2, NULL, 0);
}
#endif

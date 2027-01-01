// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2027 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
//
// WiFi. The settings live where the OEPL1 firmware keeps them (NVS namespace "wifi": ssid, pw, and ip, mask, gw,
// dns for a fixed address), so after the move from OEPL1 the AP is back on its network at once. Without a network,
// or when it can't be reached for a while, a setup hotspot (open, named OEPL2-AP-xxxx) serves the web page.
#include <DNSServer.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_wifi.h>

#include "bridge.h"

NetState net;
static DNSServer dns;
static String pass;
static uint32_t lostSince = 0, apOffAt = 0, lastBegin = 0;
static const uint32_t SETUP_AFTER_MS = 45000;      // no connection this long after boot: the hotspot
static const uint32_t FALLBACK_AFTER_MS = 300000;  // connection lost this long: the hotspot again
static uint32_t buttonDown = 0;
static bool buttonSeenUp = false;  // a press counts only once the button was seen released (a pin held low is no button)

static void loadSettings() {
    Preferences p;
    p.begin("wifi", true);
    net.ssid = p.getString("ssid", "");
    pass = p.getString("pw", "");
    if (!pass.length()) pass = p.getString("pass", "");  // OEPL1 also wrote this key
    p.end();
    if (!net.ssid.length()) {
        // what the WiFi driver itself kept (OEPL1 ran it with persistent settings)
        wifi_config_t c;
        if (esp_wifi_get_config(WIFI_IF_STA, &c) == ESP_OK && c.sta.ssid[0]) {
            net.ssid = String((const char *)c.sta.ssid);
            pass = String((const char *)c.sta.password);
            logLine("wifi: using the driver's saved network");
        }
    }
}

static void applyStaticIp() {
    Preferences p;
    p.begin("wifi", true);
    String ip = p.getString("ip", ""), mask = p.getString("mask", ""), gw = p.getString("gw", ""),
           d = p.getString("dns", "");
    p.end();
    IPAddress a, m, g, n;
    if (ip.length() && a.fromString(ip) && m.fromString(mask) && g.fromString(gw)) {
        if (!n.fromString(d)) n = g;
        WiFi.config(a, g, m, n);
        logLine("wifi: fixed address %s", ip.c_str());
    }
}

static void startStation() {
    if (!net.ssid.length()) return;
    WiFi.begin(net.ssid.c_str(), pass.c_str());
    lastBegin = millis();
}

static void startSetup() {
    if (net.apActive) return;
    WiFi.mode(WIFI_AP_STA);
    WiFi.softAP(net.apName.c_str());
    dns.start(53, "*", WiFi.softAPIP());
    net.apActive = true;
    if (WiFi.status() != WL_CONNECTED) net.mode = NET_SETUP;
    apOffAt = 0;
    logLine("wifi: setup hotspot %s on %s", net.apName.c_str(), WiFi.softAPIP().toString().c_str());
    ledSet(0, 0, 40);
    displayKick();
    sideNotify();
}

static void stopSetup() {
    dns.stop();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
    net.apActive = false;
    logLine("wifi: setup hotspot off");
    displayKick();
}

void netBegin() {
    net.apName = deviceName();
    net.mode = NET_CONNECTING;
    WiFi.persistent(false);  // the settings are ours, in NVS "wifi"
    WiFi.mode(WIFI_STA);
    String host = net.apName;
    host.toLowerCase();
    WiFi.setHostname(host.c_str());
    WiFi.setAutoReconnect(true);
    WiFi.setSleep(false);  // the link is latency-bound; this board is mains-powered
    loadSettings();
    pinMode(0, INPUT_PULLUP);  // BOOT: held for 3 s, the setup hotspot
    if (!net.ssid.length()) {
        logLine("wifi: no network saved");
        startSetup();
        return;
    }
    applyStaticIp();
    logLine("wifi: joining %s", net.ssid.c_str());
    startStation();
}

void netLoop() {
    if (net.apActive) dns.processNextRequest();
    bool up = WiFi.status() == WL_CONNECTED;
    if (up && net.mode != NET_CONNECTED) {
        net.mode = NET_CONNECTED;
        net.ip = WiFi.localIP().toString();
        lostSince = 0;
        logLine("wifi: connected to %s as %s", net.ssid.c_str(), net.ip.c_str());
        if (net.apActive) apOffAt = millis() + 60000;  // the setup page can still show the new address
        displayKick();
        sideNotify();
    } else if (!up && net.mode == NET_CONNECTED) {
        net.mode = NET_CONNECTING;
        lostSince = millis();
        logLine("wifi: connection lost");
        displayKick();
    }
    if (up) {
        static uint32_t lastRssi = 0;
        if (millis() - lastRssi > 5000) {
            lastRssi = millis();
            int r = WiFi.RSSI();
            if (abs(r - net.rssi) >= 3) {
                net.rssi = r;
                displayKick();
            }
        }
    }
    if (apOffAt && millis() > apOffAt) {
        apOffAt = 0;
        stopSetup();
        net.mode = up ? NET_CONNECTED : NET_CONNECTING;
    }
    // no connection: retry now and then; the hotspot after a while
    if (!up && net.ssid.length() && millis() - lastBegin > 30000) {
        WiFi.disconnect();
        startStation();
    }
    if (!up && !net.apActive && net.ssid.length()) {
        if (!lostSince && millis() > SETUP_AFTER_MS) startSetup();
        if (lostSince && millis() - lostSince > FALLBACK_AFTER_MS) startSetup();
    }
    // the BOOT button held for 3 s: the setup hotspot (for another network; it closes again after 10 minutes
    // when the AP is connected meanwhile)
    if (digitalRead(0) == LOW && buttonSeenUp) {
        if (!buttonDown) buttonDown = millis();
        if (millis() - buttonDown > 3000 && !net.apActive) {
            logLine("wifi: button held: setup hotspot");
            startSetup();
            if (up) apOffAt = millis() + 600000;
        }
    } else {
        buttonDown = 0;
        if (digitalRead(0) == HIGH) buttonSeenUp = true;
    }
}

bool netSave(const String &ssid, const String &pw) {
    if (!ssid.length() || ssid.length() > 32 || pw.length() > 63) return false;
    Preferences p;
    p.begin("wifi", false);
    p.putString("ssid", ssid);
    p.putString("pw", pw);
    p.end();
    net.ssid = ssid;
    pass = pw;
    logLine("wifi: saved %s, joining", ssid.c_str());
    WiFi.disconnect();
    startStation();
    net.mode = NET_CONNECTING;
    lostSince = millis();
    displayKick();
    return true;
}

static String jsonEsc(const String &s) {
    String o;
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        if ((uint8_t)c >= 0x20) o += c;
    }
    return o;
}

String netScanJson() {
    int n = WiFi.scanNetworks(false, false);
    String o = "[";
    for (int i = 0; i < n; i++) {
        if (i) o += ",";
        o += "{\"ssid\":\"" + jsonEsc(WiFi.SSID(i)) + "\",\"rssi\":" + String(WiFi.RSSI(i)) +
             ",\"open\":" + String(WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "true" : "false") + "}";
    }
    WiFi.scanDelete();
    return o + "]";
}

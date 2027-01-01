// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2027 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
//
// The web page (status, WiFi, the radio, updates) and its JSON. In setup mode every address leads to it (captive
// portal). Updates: /update_ota takes url, md5 and size as the OEPL1 firmware's does (a coordinator can use one
// code path for both), /api/update takes a file from the browser.
#include <HTTPClient.h>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>

#include "bridge.h"
#include "page.h"

OtaState ota;
static WebServer web(80);

static String esc(const String &s) {
    String o;
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        if ((uint8_t)c >= 0x20) o += c;
    }
    return o;
}
static String q(const String &s) { return "\"" + esc(s) + "\""; }

static const char *c6StateName() {
    switch (c6.state) {
        case C6_RUNNING: return "running";
        case C6_FLASHING: return "flashing";
        case C6_FAILED: return "failed";
        case C6_RESETTING: return "starting";
        default: return "unknown";
    }
}

static String statusJson() {
    String o = "{";
    o += "\"device\":" + q(deviceName()) + ",\"marker\":" + q(BRIDGE_MARKER) + ",\"version\":" + q(BRIDGE_VERSION_STR);
    o += ",\"board\":" + q(BRIDGE_BOARD) + ",\"mac\":" + q(macString()) + ",\"uptime\":" + String(upSeconds());
    o += ",\"wifi\":{\"mode\":" + q(net.mode == NET_CONNECTED ? "connected" : net.mode == NET_SETUP ? "setup" : "connecting");
    o += ",\"ssid\":" + q(net.ssid) + ",\"ip\":" + q(net.mode == NET_CONNECTED ? net.ip : String(""));
    o += ",\"rssi\":" + String(net.mode == NET_CONNECTED ? net.rssi : 0);
    o += ",\"hotspot\":" + (net.apActive ? q(net.apName) : String("null")) + "}";
    o += ",\"link\":{\"port\":" + String(LINK_PORT) + ",\"connected\":" + String(lnk.connected ? "true" : "false");
    o += ",\"peer\":" + q(lnk.connected ? lnk.peer : String("")) + ",\"since_s\":" +
         String(lnk.connected ? (millis() - lnk.since) / 1000 : 0);
    o += ",\"to_c6\":" + String((double)lnk.toC6, 0) + ",\"from_c6\":" + String((double)lnk.fromC6, 0) +
         ",\"connections\":" + String(lnk.connections) + "}";
    o += ",\"side\":{\"port\":" + String(SIDE_PORT) + ",\"connected\":" + String(side.connected ? "true" : "false");
    o += ",\"peer\":" + q(side.connected ? side.peer : String("")) + ",\"name\":" + q(side.name) + ",\"channel\":" +
         String(side.channel) + ",\"tags\":[" + String(side.tagsTotal) + "," + String(side.tagsOnline) + "]}";
    o += ",\"c6\":{\"state\":" + q(c6StateName()) + ",\"version\":" + q(c6.version) + ",\"marker\":" + q(c6.marker);
    o += ",\"channel\":" + String(c6.channel) + ",\"session\":" + String(c6.session) + ",\"coordinator\":" +
         String(c6.coordinator ? "true" : "false");
    o += ",\"image\":" + q(c6ImageVersion()) + ",\"flash_percent\":" + String(c6.flashPercent) + ",\"flash_msg\":" + q(c6.flashMsg);
    o += ",\"log\":[";
    bool first = true;
    for (int i = 0; i < 8; i++) {
        const String &l = c6.log[(c6.logHead + i) % 8];
        if (!l.length()) continue;
        if (!first) o += ",";
        o += q(l);
        first = false;
    }
    o += "]}";
    o += ",\"ota\":{\"active\":" + String(ota.active ? "true" : "false") + ",\"percent\":" + String(ota.percent) +
         ",\"msg\":" + q(ota.msg) + "}";
    return o + "}";
}

// ---- updates of this firmware
struct OtaJob {
    String url, md5;
    size_t size;
};

static void otaTask(void *arg) {
    OtaJob *j = (OtaJob *)arg;
    ota.active = true;
    ota.percent = 0;
    ota.msg = "downloading";
    HTTPClient http;
    http.begin(j->url);
    http.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
    int code = http.GET();
    bool ok = false;
    if (code == HTTP_CODE_OK && Update.begin(j->size)) {
        if (j->md5.length()) Update.setMD5(j->md5.c_str());
        // our own loop, not Update.writeStream(): that one spins while it waits for data, and the task watchdog
        // stopped the firmware halfway through a download (the idle task got no time)
        WiFiClient &s = http.getStream();
        static uint8_t buf[2048];
        size_t got = 0;
        uint32_t last = millis();
        while (got < j->size && millis() - last < 15000) {
            int a = s.available();
            if (a <= 0) {
                if (!s.connected()) break;
                delay(5);
                continue;
            }
            int n = s.read(buf, a < (int)sizeof buf ? a : sizeof buf);
            if (n <= 0) continue;
            if (Update.write(buf, n) != (size_t)n) break;
            got += n;
            last = millis();
            ota.percent = got * 100 / j->size;
            delay(1);
        }
        ok = got == j->size && Update.end(true);
        ota.msg = ok ? "done: restarting" : String("failed: ") + (got == j->size ? Update.errorString() : "the download stopped");
    } else {
        ota.msg = code == HTTP_CODE_OK ? String("failed: ") + Update.errorString() : "download failed: HTTP " + String(code);
    }
    http.end();
    logLine("update: %s", ota.msg.c_str());
    delete j;
    if (ok) {
        delay(1500);
        ESP.restart();
    }
    ota.active = false;
    vTaskDelete(NULL);
}

static void handleUpdateOta() {
    if (!web.hasArg("url") || !web.hasArg("size") || ota.active) {
        web.send(400, "text/plain", ota.active ? "busy" : "url, md5 and size needed");
        return;
    }
    OtaJob *j = new OtaJob{web.arg("url"), web.arg("md5"), (size_t)web.arg("size").toInt()};
    xTaskCreatePinnedToCore(otaTask, "ota", 8192, j, 2, NULL, 1);
    web.send(200, "text/plain", "In progress");
}

static void handleUploadData() {
    HTTPUpload &u = web.upload();
    if (u.status == UPLOAD_FILE_START) {
        ota.active = true;
        ota.msg = "receiving " + u.filename;
        if (!Update.begin(UPDATE_SIZE_UNKNOWN)) ota.msg = String("failed: ") + Update.errorString();
    } else if (u.status == UPLOAD_FILE_WRITE) {
        // the first bytes must be an ESP32-S3 application (magic E9, chip id 9): a radio image or anything else is
        // refused before it is written
        if (u.totalSize == 0 && (u.currentSize < 16 || u.buf[0] != 0xE9 || u.buf[12] != 0x09 || u.buf[13])) {
            Update.abort();
            ota.msg = "failed: not an ESP32-S3 firmware file";
        }
        if (!ota.msg.startsWith("failed") && Update.write(u.buf, u.currentSize) != u.currentSize)
            ota.msg = String("failed: ") + Update.errorString();
    } else if (u.status == UPLOAD_FILE_END) {
        ota.msg = Update.end(true) ? "done: restarting" : String("failed: ") + Update.errorString();
        logLine("update: %s", ota.msg.c_str());
    }
}

static void handleUploadDone() {
    bool ok = ota.msg.startsWith("done");
    web.send(ok ? 200 : 500, "text/plain", ota.msg);
    ota.active = false;
    if (ok) {
        delay(1500);
        ESP.restart();
    }
}

// ---- pages
static void sendPage() { web.send_P(200, "text/html", PAGE_HTML); }

static bool captive() {
    // setup mode: any other host name (the phone's connectivity check) goes to the setup page
    if (!net.apActive) return false;
    String h = web.hostHeader();
    if (h == WiFi.softAPIP().toString() || h == WiFi.localIP().toString()) return false;
    web.sendHeader("Location", "http://" + WiFi.softAPIP().toString() + "/", true);
    web.send(302, "text/plain", "");
    return true;
}

void webBegin() {
    web.on("/", HTTP_GET, [] {
        if (!captive()) sendPage();
    });
    web.on("/api/status", HTTP_GET, [] { web.send(200, "application/json", statusJson()); });
    // what the OEPL1 firmware answers at /sysinfo, so a coordinator's probe tells both apart
    web.on("/sysinfo", HTTP_GET, [] {
        web.send(200, "application/json",
                 "{\"env\":\"OEPL2_BRIDGE_" BRIDGE_BOARD "\",\"oepl2\":" + statusJson() + "}");
    });
    web.on("/api/scan", HTTP_GET, [] { web.send(200, "application/json", netScanJson()); });
    web.on("/api/wifi", HTTP_POST, [] {
        bool ok = netSave(web.arg("ssid"), web.arg("pass"));
        web.send(ok ? 200 : 400, "text/plain", ok ? "saved: joining" : "a network name (up to 32 characters) is needed");
    });
    web.on("/api/reboot", HTTP_POST, [] {
        web.send(200, "text/plain", "restarting");
        delay(500);
        ESP.restart();
    });
    web.on("/api/c6/reset", HTTP_POST, [] {
        c6Reset();
        web.send(200, "text/plain", "radio restarted");
    });
    web.on("/api/c6/flash", HTTP_POST, [] {
        bool ok = c6FlashStart();
        web.send(ok ? 200 : 409, "text/plain", ok ? "writing the radio" : "already writing");
    });
    web.on("/update_ota", HTTP_POST, handleUpdateOta);
    web.on("/api/update", HTTP_POST, handleUploadDone, handleUploadData);
    web.onNotFound([] {
        if (!captive()) web.send(404, "text/plain", "not found");
    });
    web.begin();
}

void webLoop() { web.handleClient(); }

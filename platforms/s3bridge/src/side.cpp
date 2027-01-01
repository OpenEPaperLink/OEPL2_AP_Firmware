// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2027 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
//
// The side channel (docs/side-channel.md): plain text lines on TCP port 6639, separate from the sealed link, for
// what the LCD shows. The coordinator sends "key value" lines; this end sends what it knows itself (WiFi, address,
// the C6, the link). Unknown keys are ignored both ways, so either end can add lines later.
#include <WiFi.h>

#include "bridge.h"

SideState side;
SemaphoreHandle_t sideLock;
static WiFiServer server(SIDE_PORT);
static volatile bool notifyPending = true;

void sideNotify() { notifyPending = true; }

static const char *c6Name(C6State s) {
    switch (s) {
        case C6_RUNNING: return "running";
        case C6_FLASHING: return "flashing";
        case C6_FAILED: return "failed";
        case C6_RESETTING: return "starting";
        default: return "unknown";
    }
}

static void sendOwn(WiFiClient &cl) {
    String o;
    o += "device " + deviceName() + " " + BRIDGE_MARKER + " " + macString() + "\n";
    o += "wifi " + net.ssid + "\n";
    o += "ip " + (net.mode == NET_CONNECTED ? net.ip : String("")) + "\n";
    o += "rssi " + String(net.mode == NET_CONNECTED ? net.rssi : 0) + "\n";
    o += "hotspot " + String(net.apActive ? net.apName : String("")) + "\n";
    o += String("c6 ") + c6Name(c6.state) + " " + c6.version + " " + String(c6.flashPercent) + "\n";
    o += "link " + String(lnk.connected ? 1 : 0) + " " + (lnk.connected ? lnk.peer : String("")) + "\n";
    o += "uptime " + String(upSeconds()) + "\n";
    o += ".\n";
    cl.print(o);
}

// one line from the coordinator
static bool apply(String &l) {
    l.trim();
    if (!l.length()) return false;
    int sp = l.indexOf(' ');
    String k = sp < 0 ? l : l.substring(0, sp);
    String v = sp < 0 ? String("") : l.substring(sp + 1);
    v.trim();
    if (k == "name") side.name = v;
    else if (k == "status") side.status = v;
    else if (k == "coordinator") side.coordinator = v;
    else if (k == "network") side.network = v;
    else if (k == "note") side.note = v;
    else if (k == "channel") side.channel = v.toInt();
    else if (k == "tags") {  // "tags <total> <online>": a new list follows
        int s2 = v.indexOf(' ');
        side.tagsTotal = v.toInt();
        side.tagsOnline = s2 < 0 ? 0 : v.substring(s2 + 1).toInt();
        side.nTags = 0;
    } else if (k == "tag") {  // "tag <mac> <status> <rssi> <name...>"
        if (side.nTags >= SIDE_MAX_TAGS) return false;
        SideTag &t = side.tags[side.nTags];
        int a = v.indexOf(' '), b = a < 0 ? -1 : v.indexOf(' ', a + 1), c = b < 0 ? -1 : v.indexOf(' ', b + 1);
        t.mac = a < 0 ? v : v.substring(0, a);
        t.status = a < 0 ? String("") : v.substring(a + 1, b < 0 ? v.length() : b);
        t.rssi = b < 0 ? 0 : v.substring(b + 1, c < 0 ? v.length() : c).toInt();
        t.name = c < 0 ? String("") : v.substring(c + 1);
        side.nTags++;
    } else if (k == "show") {
        return true;
    } else {
        return false;  // ping, and keys from a newer coordinator
    }
    return false;
}

static void sideTask(void *) {
    WiFiClient cl;
    String line;
    uint32_t lastOwn = 0;
    for (;;) {
        if (server.hasClient()) {
            WiFiClient n = server.available();
            if (cl) cl.stop();
            cl = n;
            line = "";
            side.connected = true;
            side.peer = cl.remoteIP().toString();
            side.lastMs = millis();
            cl.print("OEPL2-SIDE 1\n");
            notifyPending = true;
            logLine("side: %s connected", side.peer.c_str());
            displayKick();
        }
        if (cl && cl.connected()) {
            bool shown = false;
            while (cl.available()) {
                char ch = cl.read();
                if (ch == '\n') {
                    if (line.startsWith("ping")) cl.print("pong\n");
                    xSemaphoreTake(sideLock, portMAX_DELAY);
                    shown |= apply(line);
                    xSemaphoreGive(sideLock);
                    line = "";
                    side.lastMs = millis();
                } else if (ch != '\r' && line.length() < 200) {
                    line += ch;
                }
            }
            if (shown) {
                side.version++;
                displayKick();
            }
            if (notifyPending || millis() - lastOwn > 30000) {
                notifyPending = false;
                lastOwn = millis();
                sendOwn(cl);
            }
        } else if (side.connected) {
            side.connected = false;
            cl.stop();
            logLine("side: %s gone", side.peer.c_str());
            displayKick();
        }
        vTaskDelay(20);
    }
}

void sideBegin() {
    sideLock = xSemaphoreCreateMutex();
    side.channel = -1;
    server.begin();
    xTaskCreatePinnedToCore(sideTask, "side", 4096, NULL, 3, NULL, 0);
}

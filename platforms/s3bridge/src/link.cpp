// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2027 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
//
// The coordinator link: TCP port 6638 <-> the C6's link UART, byte for byte, as the ZB-GW03's bridge does. The link
// is sealed between the coordinator and the C6 (OEPL2_Protocol spec/12), so nothing here reads or changes it. One
// client at a time: a new connection replaces the old one (a coordinator that reconnects after a restart).
#include <WiFi.h>

#include "bridge.h"

LinkState lnk;
static WiFiServer server(LINK_PORT);
static volatile bool paused = false;

void linkPause(bool p) { paused = p; }

static void linkTask(void *) {
    static uint8_t buf[2048];
    WiFiClient cl;
    for (;;) {
        if (server.hasClient()) {
            WiFiClient n = server.available();
            if (cl) cl.stop();
            cl = n;
            cl.setNoDelay(true);
            while (Serial1.available()) Serial1.read();  // whatever the C6 sent to nobody
            lnk.connected = true;
            lnk.peer = cl.remoteIP().toString();
            lnk.since = millis();
            lnk.connections++;
            logLine("link: %s connected", lnk.peer.c_str());
            displayKick();
            sideNotify();
        }
        bool busy = false;
        int n = Serial1.available();
        if (n > 0) {
            n = Serial1.read(buf, n < (int)sizeof buf ? n : sizeof buf);
            if (!paused && cl && cl.connected()) cl.write(buf, n);
            lnk.fromC6 += n;
            busy = true;
        }
        if (cl && cl.connected()) {
            int m = cl.available();
            if (m > 0) {
                m = cl.read(buf, m < (int)sizeof buf ? m : sizeof buf);
                if (m > 0 && !paused) {
                    Serial1.write(buf, m);
                    lnk.toC6 += m;
                }
                busy = true;
            }
        } else if (lnk.connected) {
            lnk.connected = false;
            cl.stop();
            logLine("link: %s gone", lnk.peer.c_str());
            displayKick();
            sideNotify();
        }
        if (!busy) vTaskDelay(1);
    }
}

void linkBegin() {
    // room for a block burst from the C6 while TCP is slow for a moment
    Serial1.setRxBufferSize(16384);
    Serial1.setTxBufferSize(4096);
    Serial1.begin(C6_LINK_BAUD, SERIAL_8N1, C6_LINK_RX, C6_LINK_TX);
    server.begin();
    server.setNoDelay(true);
    xTaskCreatePinnedToCore(linkTask, "link", 6144, NULL, 10, NULL, 1);
    logLine("link: TCP %d <-> C6 UART at %d baud", LINK_PORT, C6_LINK_BAUD);
}

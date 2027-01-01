// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2027 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
//
// OEPL2 bridge for an ESP32-S3 + ESP32-C6 access point. The C6 runs the OEPL2 AP firmware and talks to the
// coordinator over its UART; this S3 firmware:
//   - joins the WiFi (the OEPL1 firmware's saved network, or one set in its setup hotspot),
//   - passes the C6's link through to TCP port 6638, byte for byte (the link is sealed end to end),
//   - writes the OEPL2 AP firmware to the C6 the first time (it carries the image),
//   - shows the AP on its LCD, from a plain-text side channel on TCP port 6639 (docs/side-channel.md),
//   - has a web page for its status, the WiFi settings and updates.
#pragma once
#include <Arduino.h>

#define BRIDGE_VERSION 0x0001
#define BRIDGE_VERSION_STR "0001"
// Lets a coordinator tell this firmware from others (like the OEPL2-AP marker of the AP firmware)
#define BRIDGE_MARKER "OEPL2-BRIDGE/s3/" BRIDGE_BOARD "/" BRIDGE_VERSION_STR
#define LINK_PORT 6638
#define SIDE_PORT 6639

// ---- WiFi (net.cpp)
enum NetMode { NET_CONNECTING, NET_CONNECTED, NET_SETUP };
struct NetState {
    NetMode mode;
    String ssid;        // configured network
    String ip;          // own address when connected
    int rssi;
    String apName;      // the setup hotspot's name
    bool apActive;      // the setup hotspot is on
};
extern NetState net;
void netBegin();
void netLoop();
bool netSave(const String &ssid, const String &pass);  // store (OEPL1's NVS keys) and connect
String netScanJson();                                   // the networks in range, as JSON

// ---- the C6 (c6.cpp)
enum C6State { C6_UNKNOWN, C6_RUNNING, C6_FLASHING, C6_FAILED, C6_RESETTING };
struct C6Info {
    C6State state;
    String version;     // from its console: "OEPL2 AP 0311 up (...)"
    String marker;
    int channel;        // from "session N, channel C"
    uint32_t session;
    bool coordinator;   // "coordinator session on UART" seen since its last start
    int flashPercent;
    String flashMsg;    // what the last flash did
    String log[8];      // its last console lines
    uint8_t logHead;
    uint32_t bootMs;    // millis() of its last start
};
extern C6Info c6;
void c6Begin();
void c6Loop();
void c6Reset();
bool c6FlashStart();            // write the carried image (in a task); false if one is running
String c6ImageVersion();        // the carried image's version, "0311"

// ---- the coordinator link, TCP <-> UART (link.cpp)
struct LinkState {
    bool connected;
    String peer;
    uint32_t since;             // millis() of the connection
    uint64_t toC6, fromC6;      // bytes
    uint32_t connections;
};
extern LinkState lnk;
void linkBegin();
void linkPause(bool p);         // while the C6 is flashed: no bytes through

// ---- the side channel (side.cpp)
#define SIDE_MAX_TAGS 12
struct SideTag {
    String mac, status, name;
    int rssi;
};
struct SideState {
    bool connected;
    uint32_t lastMs;            // last line received
    String peer;
    String name, status, coordinator, network, note;
    int channel;
    int tagsTotal, tagsOnline;
    SideTag tags[SIDE_MAX_TAGS];
    int nTags;
    uint32_t version;           // bumped on every change (the display redraws)
};
extern SideState side;
extern SemaphoreHandle_t sideLock;
void sideBegin();
void sideNotify();              // our own state changed: tell the client

// ---- the display (display.cpp) and LED
void displayBegin();
void displayKick();             // redraw soon
void ledSet(uint8_t r, uint8_t g, uint8_t b);

// ---- web page and updates (web.cpp)
void webBegin();
void webLoop();
struct OtaState {
    bool active;
    int percent;
    String msg;
};
extern OtaState ota;

// ---- settings (main.cpp)
String deviceName();            // "OEPL2-AP-1A2B": the hotspot and host name
String macString();
uint32_t upSeconds();
void logLine(const char *fmt, ...);

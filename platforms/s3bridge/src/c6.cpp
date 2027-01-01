// SPDX-License-Identifier: GPL-3.0-or-later (with the additional permission in LICENSE-EXCEPTION.md)
// Copyright (c) 2027 Jelmer Bruijn (jjwbruijn) and the OEPL2 contributors
//
// The C6: its reset and boot pins, its console (UART0, read for the LCD and the web page), and writing the OEPL2 AP
// firmware to it through its ROM bootloader. That happens once, on the first start after the move from OEPL1 (the
// C6 still runs the OEPL1 radio firmware then); after that the coordinator updates the C6 over the link, and this
// firmware only writes it again when asked (web page).
#include <Preferences.h>
#include <esp_loader.h>
#include <port/esp32_port.h>

#include "bridge.h"

C6Info c6;

// the carried image (board_build.embed_files)
extern const uint8_t bl_start[] asm("_binary_c6_bootloader_bin_start");
extern const uint8_t bl_end[] asm("_binary_c6_bootloader_bin_end");
extern const uint8_t pt_start[] asm("_binary_c6_partition_table_bin_start");
extern const uint8_t pt_end[] asm("_binary_c6_partition_table_bin_end");
extern const uint8_t od_start[] asm("_binary_c6_ota_data_initial_bin_start");
extern const uint8_t od_end[] asm("_binary_c6_ota_data_initial_bin_end");
extern const uint8_t app_start[] asm("_binary_c6_oepl2_ap_bin_start");
extern const uint8_t app_end[] asm("_binary_c6_oepl2_ap_bin_end");

struct Part {
    uint32_t addr;
    const uint8_t *data;
    size_t size;
    const char *name;
};

static String line;
static volatile bool flashing = false;

static void c6Log(const String &l) {
    c6.log[c6.logHead] = l;
    c6.logHead = (c6.logHead + 1) % 8;
}

String c6ImageVersion() {
    static String v;
    if (v.length()) return v;
    const uint8_t *p = app_start;
    size_t n = app_end - app_start;
    for (size_t i = 0; i + 20 < n; i++) {
        if (p[i] == 'O' && !memcmp(p + i, "OEPL2-AP/", 9)) {
            String m((const char *)p + i);
            v = m.substring(m.lastIndexOf('/') + 1);
            return v;
        }
    }
    return "?";
}

// 4 KB: the C6 prints 2-3 KB of boot log in its first 300 ms; with the default 256 bytes its "up" line got lost
// and a C6 that ran OEPL2 already was written again
static void consoleBegin() {
    Serial2.setRxBufferSize(4096);
    Serial2.begin(115200, SERIAL_8N1, C6_ROM_RX, C6_ROM_TX);
}

void c6Reset() {
    pinMode(C6_BOOT, OUTPUT);
    digitalWrite(C6_BOOT, HIGH);  // GPIO9 high: boot the application
    pinMode(C6_RESET, OUTPUT);
    digitalWrite(C6_RESET, LOW);
    delay(50);
    digitalWrite(C6_RESET, HIGH);
    c6.state = C6_RESETTING;
    c6.bootMs = millis();
    c6.coordinator = false;
    displayKick();
}

// one console line from the C6 (its log: "I (123) main: OEPL2 AP 0311 up (OEPL2-AP/c6/...)")
static void consoleLine(String l) {
    // drop the colour codes of the IDF log
    int e;
    while ((e = l.indexOf('\033')) >= 0) {
        int m = l.indexOf('m', e);
        l.remove(e, m < 0 ? 1 : m - e + 1);
    }
    l.trim();
    if (!l.length()) return;
    c6Log(l);
    int i;
    if ((i = l.indexOf("OEPL2 AP ")) >= 0 && l.indexOf(" up (") > i) {
        c6.version = l.substring(i + 9, i + 13);
        int a = l.indexOf('('), b = l.lastIndexOf(')');
        c6.marker = (a >= 0 && b > a) ? l.substring(a + 1, b) : String("");
        c6.state = C6_RUNNING;
        displayKick();
        sideNotify();
    } else if (l.indexOf("coordinator session on") >= 0) {
        c6.coordinator = true;
        displayKick();
    } else if ((i = l.indexOf("session ")) >= 0 && l.indexOf(", channel ") > i) {
        c6.session = l.substring(i + 8).toInt();
        c6.channel = l.substring(l.indexOf(", channel ") + 10).toInt();
        displayKick();
    } else if (l.startsWith("ESP-ROM:")) {
        c6.state = C6_RESETTING;
        c6.bootMs = millis();
    }
}

static void consolePoll() {
    while (Serial2.available()) {
        char ch = Serial2.read();
        if (ch == '\n') {
            consoleLine(line);
            line = "";
        } else if (ch != '\r' && line.length() < 240) {
            line += ch;
        }
    }
}

static bool writePart(const Part &p, uint32_t &done, uint32_t total) {
    static uint8_t buf[1024];
    if (esp_loader_flash_start(p.addr, p.size, sizeof buf) != ESP_LOADER_SUCCESS) {
        c6.flashMsg = String("erasing for ") + p.name + " failed";
        return false;
    }
    for (size_t off = 0; off < p.size; off += sizeof buf) {
        size_t n = p.size - off < sizeof buf ? p.size - off : sizeof buf;
        if (p.data) {
            memcpy(buf, p.data + off, n);
        } else {
            memset(buf, 0xFF, n);  // an erased region
        }
        if (esp_loader_flash_write(buf, n) != ESP_LOADER_SUCCESS) {
            c6.flashMsg = String("writing ") + p.name + " failed";
            return false;
        }
        done += n;
        int pc = done * 100 / total;
        if (pc != c6.flashPercent) {
            c6.flashPercent = pc;
            displayKick();
        }
    }
#if MD5_ENABLED
    if (p.data && esp_loader_flash_verify() != ESP_LOADER_SUCCESS) {
        c6.flashMsg = String(p.name) + ": MD5 does not match";
        return false;
    }
#endif
    return true;
}

static bool flashNow() {
    const Part parts[] = {
        {0x9000, NULL, 0x7000, "nvs"},  // the OEPL1 radio's settings (and phy_init): OEPL2 starts clean
        {0x0, bl_start, (size_t)(bl_end - bl_start), "bootloader"},
        {0x8000, pt_start, (size_t)(pt_end - pt_start), "partition table"},
        {0x10000, od_start, (size_t)(od_end - od_start), "OTA data"},
        {0x20000, app_start, (size_t)(app_end - app_start), "application"},
    };
    uint32_t total = 0, done = 0;
    for (auto &p : parts) total += p.size;

    Serial2.end();
    const loader_esp32_config_t cfg = {
        .baud_rate = 115200,
        .uart_port = 2,
        .uart_rx_pin = C6_ROM_RX,
        .uart_tx_pin = C6_ROM_TX,
        .reset_trigger_pin = C6_RESET,
        .gpio0_trigger_pin = C6_BOOT,
    };
    bool ok = false;
    do {
        if (loader_port_esp32_init(&cfg) != ESP_LOADER_SUCCESS) {
            c6.flashMsg = "the UART to the C6 could not be opened";
            break;
        }
        esp_loader_connect_args_t ca = ESP_LOADER_CONNECT_DEFAULT();
        if (esp_loader_connect(&ca) != ESP_LOADER_SUCCESS) {
            c6.flashMsg = "the C6's bootloader did not answer";
            loader_port_esp32_deinit();
            break;
        }
        if (esp_loader_get_target() != ESP32C6_CHIP) {
            c6.flashMsg = "the radio is not an ESP32-C6";
            loader_port_esp32_deinit();
            break;
        }
        if (esp_loader_change_transmission_rate(460800) == ESP_LOADER_SUCCESS)
            loader_port_change_transmission_rate(460800);
        uint32_t fs = 0;
        if (esp_loader_flash_detect_size(&fs) == ESP_LOADER_SUCCESS) logLine("c6: flash %lu KB", (unsigned long)fs / 1024);
        if (fs && fs < 4 * 1024 * 1024) {
            c6.flashMsg = "the C6 has less than 4 MB of flash";
            loader_port_esp32_deinit();
            break;
        }
        ok = true;
        for (auto &p : parts) {
            logLine("c6: writing %s (%u bytes at 0x%x)", p.name, (unsigned)p.size, (unsigned)p.addr);
            if (!writePart(p, done, total)) {
                ok = false;
                break;
            }
        }
        loader_port_esp32_deinit();
    } while (false);
    consoleBegin();
    c6Reset();
    return ok;
}

static void flashTask(void *) {
    c6.state = C6_FLASHING;
    c6.flashPercent = 0;
    c6.flashMsg = "writing OEPL2 AP " + c6ImageVersion();
    linkPause(true);
    ledSet(24, 0, 24);
    displayKick();
    sideNotify();
    logLine("c6: writing OEPL2 AP %s", c6ImageVersion().c_str());
    bool ok = flashNow();
    if (ok) {
        // it must come up as OEPL2 now
        uint32_t t0 = millis();
        while (c6.state != C6_RUNNING && millis() - t0 < 10000) {
            consolePoll();
            delay(20);
        }
        ok = c6.state == C6_RUNNING;
        if (!ok) c6.flashMsg = "written, but the C6 did not start OEPL2";
    }
    if (ok) {
        Preferences p;
        p.begin("oepl2br", false);
        p.putString("c6ver", c6ImageVersion());
        p.end();
        c6.flashMsg = "OEPL2 AP " + c6.version + " written and running";
    } else {
        c6.state = C6_FAILED;
    }
    logLine("c6: %s", c6.flashMsg.c_str());
    linkPause(false);
    ledSet(0, 0, 0);
    flashing = false;
    displayKick();
    sideNotify();
    vTaskDelete(NULL);
}

bool c6FlashStart() {
    if (flashing) return false;
    flashing = true;
    xTaskCreatePinnedToCore(flashTask, "c6flash", 8192, NULL, 5, NULL, 0);
    return true;
}

void c6Begin() {
    consoleBegin();
    Preferences p;
    p.begin("oepl2br", true);
    String done = p.getString("c6ver", "");
    p.end();
    if (done.length()) {
        // the C6 runs on (this firmware restarting, e.g. after its own update, doesn't cut the radio's session);
        // its console shows what it runs at its next start or session
        logLine("c6: OEPL2 AP written before (%s); updates come over the link", done.c_str());
        c6.state = C6_RUNNING;
        c6.version = done;
        return;
    }
    c6Reset();
    // the first start after the move from OEPL1: does the C6 run OEPL2 already (e.g. flashed by hand)?
    uint32_t t0 = millis();
    while (c6.state != C6_RUNNING && millis() - t0 < 4000) {
        consolePoll();
        delay(20);
    }
    if (c6.state == C6_RUNNING) {
        logLine("c6: runs OEPL2 AP %s already", c6.version.c_str());
        Preferences w;
        w.begin("oepl2br", false);
        w.putString("c6ver", c6.version);
        w.end();
        return;
    }
    logLine("c6: no OEPL2 AP on the C6: writing it");
    c6FlashStart();
}

void c6Loop() {
    if (flashing) return;
    consolePoll();
    // a C6 that started and never said "up": not OEPL2 (or not working)
    if (c6.state == C6_RESETTING && millis() - c6.bootMs > 15000) {
        c6.state = C6_UNKNOWN;
        displayKick();
    }
}

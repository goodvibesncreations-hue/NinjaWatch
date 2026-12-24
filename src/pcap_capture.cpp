// Wi-Fi PCAP capture -- see include/pcap_capture.h.
#include "pcap_capture.h"

#if !defined(ESP_PLATFORM)
// The browser emulator has no radio and no PSRAM: capture is a no-op there,
// but main.cpp still references these, so give it empty stand-ins.
namespace Pcap {
bool begin()      { return false; }
bool available()  { return false; }
bool toggle()     { return false; }
bool capturing()  { return false; }
void clear()      {}
void feed(const uint8_t*, uint16_t, int8_t, uint8_t) {}
uint32_t frames()   { return 0; }
uint32_t bytes()    { return 0; }
uint32_t capacity() { return 0; }
bool full()         { return false; }
size_t dumpUsb(Writer) { return 0; }
}
#else

#include "clock.h"
#include <Arduino.h>
#include <esp_timer.h>
#include <esp_heap_caps.h>

namespace Pcap {
namespace {
// PCAP, classic format, link type 105 (LINKTYPE_IEEE802_11: raw 802.11, no
// radiotap). A management/data frame is at most 2324 bytes on air.
constexpr uint32_t MAGIC   = 0xa1b2c3d4;
constexpr uint16_t V_MAJ   = 2, V_MIN = 4;
constexpr uint32_t SNAPLEN = 2324;
constexpr uint32_t LINKTYPE = 105;

// How much to keep. PSRAM boards (the watch, the S3s) have room for a real
// session; a board without PSRAM gets a small buffer so capture still works
// for a short grab.
#if defined(BOARD_HAS_PSRAM)
constexpr size_t CAP_BYTES = 2 * 1024 * 1024;
#else
constexpr size_t CAP_BYTES = 96 * 1024;
#endif

struct GlobalHeader {
    uint32_t magic;
    uint16_t vmaj, vmin;
    int32_t  thiszone;
    uint32_t sigfigs;
    uint32_t snaplen;
    uint32_t network;
} __attribute__((packed));

struct RecordHeader {
    uint32_t ts_sec, ts_usec, incl_len, orig_len;
} __attribute__((packed));

uint8_t* s_buf = nullptr;
size_t   s_cap = 0;
size_t   s_len = 0;          // bytes written, including the global header
volatile bool s_on = false;
bool     s_full = false;
uint32_t s_frames = 0;
portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

void writeGlobalHeader() {
    GlobalHeader g = { MAGIC, V_MAJ, V_MIN, 0, 0, SNAPLEN, LINKTYPE };
    memcpy(s_buf, &g, sizeof g);
    s_len = sizeof g;
    s_frames = 0;
    s_full = false;
}
}  // namespace

bool begin() {
    if (s_buf) return true;
    s_buf = (uint8_t*)heap_caps_malloc(CAP_BYTES, MALLOC_CAP_SPIRAM);
    if (!s_buf) s_buf = (uint8_t*)heap_caps_malloc(CAP_BYTES, MALLOC_CAP_8BIT);
    if (!s_buf) { Serial.println("[pcap] no room for a capture buffer"); return false; }
    s_cap = CAP_BYTES;
    writeGlobalHeader();
    Serial.printf("[pcap] ready: %u KB buffer\n", (unsigned)(s_cap / 1024));
    return true;
}

bool available() { return s_buf != nullptr; }

bool toggle() {
    if (!s_buf) return false;
    s_on = !s_on;
    Serial.printf("[pcap] capture %s (%lu frames, %lu bytes)\n",
                  s_on ? "ON" : "off", (unsigned long)s_frames, (unsigned long)s_len);
    return s_on;
}

bool capturing() { return s_on; }
bool full()      { return s_full; }
uint32_t frames()   { return s_frames; }
uint32_t bytes()    { return (uint32_t)s_len; }
uint32_t capacity() { return (uint32_t)s_cap; }

void clear() {
    s_on = false;
    portENTER_CRITICAL(&s_mux);
    writeGlobalHeader();
    portEXIT_CRITICAL(&s_mux);
    Serial.println("[pcap] cleared");
}

void feed(const uint8_t* frame, uint16_t len, int8_t /*rssi*/, uint8_t /*channel*/) {
    if (!s_on || !s_buf || !frame || !len) return;
    uint32_t keep = len;
    if (keep > SNAPLEN) keep = SNAPLEN;
    // esp_timer is microseconds since boot. Give each frame a real wall-clock
    // second when the clock is set, so Wireshark shows the time of day.
    const int64_t us = esp_timer_get_time();
    const uint32_t sec = Clock::isSet() ? (uint32_t)Clock::nowEpoch() : (uint32_t)(us / 1000000);
    const uint32_t usec = (uint32_t)(us % 1000000);

    portENTER_CRITICAL(&s_mux);
    if (s_on && s_len + sizeof(RecordHeader) + keep <= s_cap) {
        RecordHeader r = { sec, usec, keep, len };
        memcpy(s_buf + s_len, &r, sizeof r);
        s_len += sizeof r;
        memcpy(s_buf + s_len, frame, keep);
        s_len += keep;
        s_frames++;
    } else if (s_on) {
        s_on = false;      // full: stop here rather than overwrite the session
        s_full = true;
    }
    portEXIT_CRITICAL(&s_mux);
}

size_t dumpUsb(Writer write) {
    if (!s_buf || !write) return 0;
    s_on = false;          // freeze the buffer so it streams consistently
    write("=== PCAP BEGIN ===\n", 19);
    // The payload is base64, 57 raw bytes (76 chars) per line, so a plain
    // terminal log can be pasted back together. wifi_pcap_pull.py decodes it.
    static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char line[80];
    size_t pos = 0, sent = 0;
    const size_t total = s_len;
    while (pos < total) {
        int n = 0;
        size_t chunk = total - pos < 57 ? total - pos : 57;
        for (size_t i = 0; i < chunk; i += 3) {
            const uint32_t b0 = s_buf[pos + i];
            const uint32_t b1 = (i + 1 < chunk) ? s_buf[pos + i + 1] : 0;
            const uint32_t b2 = (i + 2 < chunk) ? s_buf[pos + i + 2] : 0;
            const uint32_t v = (b0 << 16) | (b1 << 8) | b2;
            line[n++] = B64[(v >> 18) & 0x3F];
            line[n++] = B64[(v >> 12) & 0x3F];
            line[n++] = (i + 1 < chunk) ? B64[(v >> 6) & 0x3F] : '=';
            line[n++] = (i + 2 < chunk) ? B64[v & 0x3F] : '=';
        }
        line[n++] = '\n';
        if (!write(line, (size_t)n)) break;
        pos += chunk;
        sent += (size_t)n;
    }
    char tail[64];
    const int tn = snprintf(tail, sizeof tail, "=== PCAP END %lu bytes %lu frames ===\n",
                            (unsigned long)total, (unsigned long)s_frames);
    write(tail, (size_t)tn);
    return sent;
}
}  // namespace Pcap
#endif  // ESP_PLATFORM

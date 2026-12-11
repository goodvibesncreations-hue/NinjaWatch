// NinjaWatch — SKY's WiFi feed, receiver UART, settings and console. See
// include/sky_link.h. The hardware halves are behind ARDUINO_ARCH_ESP32; the
// emulator gets the settings, the console and the demo traffic.
#include "sky_link.h"
#include "gnss.h"
#include <Arduino.h>
#include <Preferences.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <new>

// HTTPS for the feed: everywhere but the classic ESP32. Its 4 MB boards (the
// CYDs) have two 1.9 MB app slots and the TLS client is ~120 KB more than
// either has left, so there the feed is plain HTTP (see sky_link.h).
#if defined(ARDUINO_ARCH_ESP32) && !defined(CONFIG_IDF_TARGET_ESP32) && !defined(SKY_NO_TLS)
#define SKY_TLS 1
#else
#define SKY_TLS 0
#endif

#if defined(ARDUINO_ARCH_ESP32)
#include <WiFi.h>
#include <WiFiClient.h>
#if SKY_TLS
#include <WiFiClientSecure.h>
#endif
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include "ota_wifi.h"
#endif

#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION "dev"
#endif

// The receiver's port: only where a build says so (the 2.8" CYDs), since on
// other boards GPIO35 is PSRAM, a button, or nothing at all.
#if defined(SKY_RECEIVER) && defined(ARDUINO_ARCH_ESP32)
#define SKY_RX_ON 1
#ifndef SKY_RX_PIN
#if defined(CYD_GPS)
#define SKY_RX_PIN 27     // CN1: the GPS has P3's GPIO35
#else
#define SKY_RX_PIN 35     // P3
#endif
#endif
#ifndef SKY_SERIAL
#define SKY_SERIAL Serial1
#endif
#else
#define SKY_RX_ON 0
#endif

namespace SkyLink {
namespace {

Sky::Source s_source = Sky::Source::OFF;
uint16_t    s_range  = 25;
bool        s_homeSaved = false;
int32_t     s_homeLat7 = 0, s_homeLon7 = 0;
#if SKY_TLS
char        s_feed[96] = "https://api.adsb.lol";
#else
char        s_feed[96] = "http://api.adsb.lol";
#endif
uint32_t    s_baud = 0;                // 0: search
bool        s_open = false;
bool        s_demo = false;
uint32_t    s_lastAlertMs = 0;
bool        s_begun = false;
volatile bool s_openReq = false;

// Feed state, shared with the worker task.
volatile uint32_t s_feedOkMs = 0;      // millis() of the last good answer
volatile uint16_t s_feedCount = 0;     // aircraft in it
volatile int      s_feedHttp = 0;      // the last HTTP status, or 0
char              s_feedErr[40] = "";  // why the last one failed, "" if it did not
uint32_t          s_nextFetchMs = 0;

const uint16_t RANGES[] = { 10, 25, 50, 100 };

void save() {
    Preferences p;
    p.begin("sky", false);
    p.putUChar("src", (uint8_t)s_source);
    p.putUInt("rng", s_range);
    p.putBool("home", s_homeSaved);
    p.putUInt("hlat", (uint32_t)s_homeLat7);
    p.putUInt("hlon", (uint32_t)s_homeLon7);
    p.putString("feed", s_feed);
    p.putUInt("baud", s_baud);
    p.end();
}

void load() {
    Preferences p;
    p.begin("sky", true);
    s_source = (Sky::Source)(p.getUChar("src", 0) & 3);
    s_range  = (uint16_t)p.getUInt("rng", 25);
    s_homeSaved = p.getBool("home", false);
    s_homeLat7 = (int32_t)p.getUInt("hlat", 0);
    s_homeLon7 = (int32_t)p.getUInt("hlon", 0);
    char f[sizeof s_feed] = "";
    p.getString("feed", f, sizeof f);
    if (f[0]) { strncpy(s_feed, f, sizeof s_feed - 1); s_feed[sizeof s_feed - 1] = 0; }
    s_baud = p.getUInt("baud", 0);
    p.end();
    if (!receiverBuilt() && Sky::usesReceiver(s_source))
        s_source = Sky::usesWifi(s_source) ? Sky::Source::WIFI : Sky::Source::OFF;
}

// Home: a fresh GPS fix wins, then the saved location.
void refreshHome(uint32_t now) {
    const Gnss::Fix& f = Gnss::fix();
    if (f.valid && Gnss::fresh(now)) { Sky::setHome(f.lat7 / 1e7, f.lon7 / 1e7); return; }
    if (s_homeSaved) {
        double la, lo;
        if (!Sky::home(la, lo) || lround(la * 1e7) != s_homeLat7 || lround(lo * 1e7) != s_homeLon7)
            Sky::setHome(s_homeLat7 / 1e7, s_homeLon7 / 1e7);
    }
}

// ---- the lock ----------------------------------------------------------------
#if defined(ARDUINO_ARCH_ESP32)
SemaphoreHandle_t s_lock = nullptr;
#endif

// ---- the receiver ------------------------------------------------------------
#if SKY_RX_ON
bool     s_rxOn = false;
char     s_rxLine[160];
uint8_t  s_rxLen = 0;
uint32_t s_rxBaud = 115200;
uint32_t s_rxBaudAt = 0;
uint32_t s_rxBytes = 0;
uint32_t s_rxLastGood = 0;
const uint32_t RX_BAUDS[] = { 115200, 921600, 230400, 57600 };
uint8_t  s_rxBaudIdx = 0;

void rxStart() {
    if (s_rxOn) return;
    s_rxBaud = s_baud ? s_baud : RX_BAUDS[s_rxBaudIdx];
    SKY_SERIAL.setRxBufferSize(2048);
    // TX -1: nothing is sent to the module. Both pins given, so the core does
    // not fill in Serial1's defaults (GPIO9/10, the flash chip's own pins).
    SKY_SERIAL.begin(s_rxBaud, SERIAL_8N1, SKY_RX_PIN, -1);
    s_rxOn = true; s_rxLen = 0; s_rxBaudAt = millis();
    Serial.printf("[sky] receiver on GPIO%d at %lu baud\n", SKY_RX_PIN, (unsigned long)s_rxBaud);
}
void rxStop() {
    if (!s_rxOn) return;
    SKY_SERIAL.end();
    s_rxOn = false;
    Serial.println("[sky] receiver off");
}
void rxTick(uint32_t now) {
    if (!s_rxOn) return;
    int budget = 1536;                          // bytes a loop, so a flood cannot stall the screen
    while (budget-- > 0 && SKY_SERIAL.available()) {
        const char c = (char)SKY_SERIAL.read();
        s_rxBytes++;
        if (c == '\n' || c == '\r' || (c == ';' && s_rxLen && (s_rxLine[0] == '*' || s_rxLine[0] == '@'))) {
            if (c == ';' && s_rxLen < sizeof s_rxLine - 1) s_rxLine[s_rxLen++] = ';';
            s_rxLine[s_rxLen] = 0;
            if (s_rxLen) {
                lock();
                const bool ok = Sky::rxLine(s_rxLine, now);
                unlock();
                if (ok) s_rxLastGood = now;
            }
            s_rxLen = 0;
        } else if (s_rxLen < sizeof s_rxLine - 1) {
            s_rxLine[s_rxLen++] = c;
        } else {
            s_rxLen = 0;                         // a line too long to be ours
        }
    }
    // Nothing good in fifteen seconds at this speed: the next one.
    if (!s_baud && now - s_rxBaudAt > 15000 && (!s_rxLastGood || now - s_rxLastGood > 15000)) {
        s_rxBaudIdx = (uint8_t)((s_rxBaudIdx + 1) % (sizeof RX_BAUDS / sizeof RX_BAUDS[0]));
        s_rxBaud = RX_BAUDS[s_rxBaudIdx];
        SKY_SERIAL.updateBaudRate(s_rxBaud);
        s_rxBaudAt = now;
    }
}
#endif

void applyReceiver() {
#if SKY_RX_ON
    if (Sky::usesReceiver(s_source)) rxStart(); else rxStop();
#endif
}

// ---- the WiFi feed -----------------------------------------------------------
#if defined(ARDUINO_ARCH_ESP32)
enum class Join : uint8_t { IDLE, JOINING, UP, NO_WIFI, FAILED };
Join          s_join = Join::IDLE;
uint32_t      s_joinAt = 0;
char          s_ssid[33] = "";
TaskHandle_t  s_task = nullptr;
volatile bool s_taskDone = false;

void setErr(const char* e) { strncpy(s_feedErr, e, sizeof s_feedErr - 1); s_feedErr[sizeof s_feedErr - 1] = 0; }

// "https://host[:port][/path]" -> its parts. The path, if given, is used as it
// is when it names a .json file (a local receiver's aircraft.json); otherwise
// the point query is appended to it.
struct Url { bool tls; char host[64]; uint16_t port; char path[96]; };
bool parseUrl(const char* u, Url& out, uint16_t range) {
    out.tls = !strncasecmp(u, "https://", 8);
    const char* p = out.tls ? u + 8 : !strncasecmp(u, "http://", 7) ? u + 7 : nullptr;
    if (!p) return false;
    const char* slash = strchr(p, '/');
    const char* colon = strchr(p, ':');
    if (colon && slash && colon > slash) colon = nullptr;
    const char* hostEnd = colon ? colon : slash ? slash : p + strlen(p);
    const size_t hl = (size_t)(hostEnd - p);
    if (!hl || hl >= sizeof out.host) return false;
    memcpy(out.host, p, hl); out.host[hl] = 0;
    out.port = colon ? (uint16_t)atoi(colon + 1) : (out.tls ? 443 : 80);
    const char* base = slash ? slash : "";
    size_t bl = strlen(base);
    while (bl && base[bl - 1] == '/') bl--;
    if (bl >= 5 && !strncasecmp(base + bl - 5, ".json", 5)) {
        snprintf(out.path, sizeof out.path, "%.*s", (int)bl, base);
        return true;
    }
    char q[48];
    if (!Sky::feedPath(q, sizeof q, range)) return false;
    snprintf(out.path, sizeof out.path, "%.*s%s", (int)bl, base, q);
    return true;
}

void worker(void*) {
    const uint32_t t0 = millis();
    s_feedHttp = 0;
    Url u;
    if (!parseUrl(s_feed, u, s_range)) {
        setErr(Sky::feedPath(nullptr, 0, 0) ? "BAD FEED ADDRESS" : "NO HOME LOCATION");
        s_taskDone = true; vTaskDelete(nullptr); return;
    }
    WiFiClient plain;
#if SKY_TLS
    WiFiClientSecure* sec = nullptr;
#endif
    Client* c = &plain;
#if !SKY_TLS
    if (u.tls) {
        setErr("NO HTTPS ON THIS BOARD: SKY FEED http://...");
        s_taskDone = true; vTaskDelete(nullptr); return;
    }
#else
    if (u.tls) {
        // A handshake wants ~40 KB in one piece; short of that it fails part
        // way and leaves the heap in pieces, so it is not tried at all.
        const size_t big = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
        if (big < 42000) {
            char e[40];
            snprintf(e, sizeof e, "LOW MEMORY FOR HTTPS (%u KB)", (unsigned)(big / 1024));
            setErr(e);
            s_taskDone = true; vTaskDelete(nullptr); return;
        }
        sec = new (std::nothrow) WiFiClientSecure();
        if (!sec) { setErr("LOW MEMORY FOR HTTPS"); s_taskDone = true; vTaskDelete(nullptr); return; }
        sec->setInsecure();            // a public, read-only feed: nothing secret either way
        sec->setHandshakeTimeout(12);
        c = sec;
    }
#endif
    bool ok = false;
    if (!c->connect(u.host, u.port)) {
        setErr(u.tls ? "COULD NOT REACH FEED (TLS)" : "COULD NOT REACH FEED");
    } else {
        char req[256];
        // HTTP/1.0: the answer comes whole, never chunked.
        const int n = snprintf(req, sizeof req,
            "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: NinjaWatch/%s\r\nAccept: application/json\r\nConnection: close\r\n\r\n",
            u.path, u.host, FIRMWARE_VERSION);
        c->write((const uint8_t*)req, (size_t)n);
        Sky::FeedParser* fp = new (std::nothrow) Sky::FeedParser();
        if (!fp) {
            setErr("LOW MEMORY");
        } else {
            fp->begin(millis());
            uint8_t buf[512];
            char head[4];               // the last bytes of the headers, to find their end
            uint8_t hn = 0;
            bool inBody = false, gotStatus = false;
            char status[16]; uint8_t sl = 0;
            uint32_t last = millis();
            while (millis() - last < 8000) {
                const int a = c->available();
                if (a <= 0) { if (!c->connected()) break; delay(10); continue; }
                const int r = c->read(buf, a < (int)sizeof buf ? a : (int)sizeof buf);
                if (r <= 0) continue;
                last = millis();
                int i = 0;
                while (!inBody && i < r) {
                    const char ch = (char)buf[i++];
                    if (!gotStatus) {
                        if (ch == '\n') { status[sl] = 0; gotStatus = true; const char* sp = strchr(status, ' '); s_feedHttp = sp ? atoi(sp + 1) : 0; }
                        else if (sl < sizeof status - 1) status[sl++] = ch;
                    }
                    head[hn & 3] = ch; hn++;
                    if (hn >= 4 && head[(hn - 4) & 3] == '\r' && head[(hn - 3) & 3] == '\n' &&
                        head[(hn - 2) & 3] == '\r' && head[(hn - 1) & 3] == '\n') inBody = true;
                }
                if (inBody && i < r) {
                    if (s_feedHttp != 200) break;
                    lock();
                    fp->feed((const char*)buf + i, (size_t)(r - i));
                    unlock();
                }
            }
            if (s_feedHttp == 200) {
                ok = true;
                s_feedCount = fp->aircraft();
                s_feedOkMs = millis();
                s_feedErr[0] = 0;
            } else if (s_feedHttp >= 300 && s_feedHttp < 400 && !u.tls) {
                char e[40];
                snprintf(e, sizeof e, "FEED WANTS HTTPS (HTTP %d)", s_feedHttp);
                setErr(e);
            } else if (s_feedHttp == 429) {
                setErr("FEED'S DAILY LIMIT USED UP");
                s_nextFetchMs = millis() + 15 * 60 * 1000UL;
            } else if (s_feedHttp) {
                char e[40];
                snprintf(e, sizeof e, "FEED SAID HTTP %d", s_feedHttp);
                setErr(e);
            } else {
                setErr("NO ANSWER FROM FEED");
            }
            delete fp;
        }
        c->stop();
    }
#if SKY_TLS
    delete sec;
#endif
    Serial.printf("[sky] feed %s in %lu ms: %u aircraft%s%s\n", ok ? "ok" : "failed",
                  (unsigned long)(millis() - t0), (unsigned)s_feedCount, s_feedErr[0] ? ", " : "", s_feedErr);
    s_taskDone = true;
    vTaskDelete(nullptr);
}

void joinStart() {
    const uint8_t n = OtaWifi::savedCount();
    if (!n) { s_join = Join::NO_WIFI; return; }
    // The one marked USE if it has joined before, else any that has, else USE
    // (HUMAN SENSING's rule, for the same reason: no scan, so no waiting).
    const uint8_t use = OtaWifi::savedUse() < n ? OtaWifi::savedUse() : 0;
    int k = OtaWifi::savedResult(use) == OtaWifi::SavedResult::JOINED ? use : -1;
    for (uint8_t i = 0; i < n && k < 0; i++)
        if (OtaWifi::savedResult(i) == OtaWifi::SavedResult::JOINED) k = i;
    if (k < 0) k = use;
    strncpy(s_ssid, OtaWifi::savedSsidAt((uint8_t)k), sizeof s_ssid - 1);
    s_ssid[sizeof s_ssid - 1] = 0;
    char pass[65] = "";
    OtaWifi::savedPassAt((uint8_t)k, pass, sizeof pass);
    WiFi.mode(WIFI_STA);
    WiFi.begin(s_ssid, pass[0] ? pass : nullptr);
    memset(pass, 0, sizeof pass);
    s_join = Join::JOINING;
    s_joinAt = millis();
    s_nextFetchMs = 0;
}

void joinStop() {
    // Let a fetch in flight finish: its socket and its heap are its own.
    const uint32_t t0 = millis();
    while (s_task && !s_taskDone && millis() - t0 < 15000) delay(20);
    s_task = nullptr;
    if (s_join != Join::IDLE) {
        WiFi.disconnect(false, false);
        WiFi.setAutoReconnect(true);
    }
    s_join = Join::IDLE;
}

void feedTick(uint32_t now) {
    if (s_task && s_taskDone) s_task = nullptr;
    if (!s_open || !Sky::usesWifi(s_source) || s_demo) return;
    if (s_join == Join::IDLE) joinStart();
    if (s_join == Join::JOINING) {
        if (WiFi.status() == WL_CONNECTED) { s_join = Join::UP; Serial.printf("[sky] joined %s\n", s_ssid); }
        else if (now - s_joinAt > 20000) { s_join = Join::FAILED; }
        return;
    }
    if (s_join == Join::FAILED) {
        if (now - s_joinAt > 30000) { WiFi.disconnect(false, false); s_join = Join::IDLE; }
        return;
    }
    if (s_join != Join::UP) return;
    if (WiFi.status() != WL_CONNECTED) { s_join = Join::JOINING; s_joinAt = now; return; }
    if (s_task || (s_nextFetchMs && (int32_t)(now - s_nextFetchMs) < 0)) return;
    double la, lo;
    if (!Sky::home(la, lo)) { setErr("NO HOME LOCATION"); s_nextFetchMs = now + 2000; return; }
    s_nextFetchMs = now + REFRESH_MS;
    s_taskDone = false;
    const bool tls = SKY_TLS && !strncasecmp(s_feed, "https://", 8);
    if (xTaskCreatePinnedToCore(worker, "skyfeed", tls ? 9216 : 6144, nullptr, 1, &s_task, 1) != pdPASS) {
        s_task = nullptr;
        setErr("LOW MEMORY");
    }
}
#endif

}  // namespace

// ---- public ------------------------------------------------------------------

void lock() {
#if defined(ARDUINO_ARCH_ESP32)
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
#endif
}
void unlock() {
#if defined(ARDUINO_ARCH_ESP32)
    if (s_lock) xSemaphoreGive(s_lock);
#endif
}

bool receiverBuilt() { return SKY_RX_ON != 0; }

void begin() {
    if (s_begun) return;
    s_begun = true;
#if defined(ARDUINO_ARCH_ESP32)
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
#endif
    load();
    applyReceiver();
}

void tick(uint32_t now) {
    if (!s_begun) return;
    if (s_source == Sky::Source::OFF && !s_demo) return;
    refreshHome(now);
#if SKY_RX_ON
    rxTick(now);
#endif
#if defined(ARDUINO_ARCH_ESP32)
    feedTick(now);
#endif
    if (s_demo) demo(now);
    static uint32_t lastTidy = 0;
    if (now - lastTidy > 1000) {
        lastTidy = now;
        lock();
        // The feed's aircraft are refreshed every 10 s; one gone from three
        // answers in a row has gone. The receiver's are heard every second.
        Sky::expire(now, 45000);
        Sky::sort();
        unlock();
    }
}

void openScreen() {
    s_open = true;
    s_feedErr[0] = 0;
}

void closeScreen() {
    s_open = false;
#if defined(ARDUINO_ARCH_ESP32)
    joinStop();
#endif
}

bool screenOpen() { return s_open; }

bool wantsWifi() {
#if defined(ARDUINO_ARCH_ESP32)
    return Sky::usesWifi(s_source) && !s_demo;
#else
    return false;
#endif
}

Sky::Source source() { return s_source; }

void cycleSource() {
    uint8_t v = (uint8_t)s_source;
    do { v = (uint8_t)((v + 1) & 3); } while (!receiverBuilt() && Sky::usesReceiver((Sky::Source)v));
    s_source = (Sky::Source)v;
    save();
    applyReceiver();
}

uint16_t rangeNm() { return s_range; }
void cycleRange() {
    uint8_t i = 0;
    while (i < 4 && RANGES[i] != s_range) i++;
    s_range = RANGES[(i + 1) % 4];
    s_nextFetchMs = 0;
    save();
}

bool hasHome() { double a, b; return Sky::home(a, b); }

void statusLine(char* out, size_t cap, uint32_t now) {
    if (s_demo) { snprintf(out, cap, "DEMO TRAFFIC (SKY DEMO again to stop)"); return; }
    if (s_source == Sky::Source::OFF) { snprintf(out, cap, "SOURCE OFF: tap SOURCE"); return; }
    if (!hasHome() && Sky::usesWifi(s_source)) { snprintf(out, cap, "SET YOUR LOCATION ON THE FLASHER PAGE"); return; }
    char feed[48] = "", rx[40] = "";
#if defined(ARDUINO_ARCH_ESP32)
    if (Sky::usesWifi(s_source)) {
        switch (s_join) {
            case Join::IDLE:    snprintf(feed, sizeof feed, "WIFI: STARTING"); break;
            case Join::NO_WIFI: snprintf(feed, sizeof feed, "WIFI: ADD A NETWORK IN SETTINGS"); break;
            case Join::JOINING: snprintf(feed, sizeof feed, "WIFI: JOINING %.16s", s_ssid); break;
            case Join::FAILED:  snprintf(feed, sizeof feed, "WIFI: COULD NOT JOIN %.12s", s_ssid); break;
            case Join::UP:
                if (s_feedErr[0]) snprintf(feed, sizeof feed, "%s", s_feedErr);
                else if (s_feedOkMs) snprintf(feed, sizeof feed, "FEED: %u AIRCRAFT, %lus AGO", (unsigned)s_feedCount,
                                              (unsigned long)((now - s_feedOkMs) / 1000));
                else snprintf(feed, sizeof feed, "FEED: ASKING...");
                break;
        }
    }
#else
    if (Sky::usesWifi(s_source)) snprintf(feed, sizeof feed, "FEED: EMULATOR");
#endif
#if SKY_RX_ON
    if (Sky::usesReceiver(s_source)) {
        if (s_rxLastGood && now - s_rxLastGood < 10000) snprintf(rx, sizeof rx, "RX: %lu MSGS", (unsigned long)Sky::rxGood());
        else if (s_rxBytes) snprintf(rx, sizeof rx, "RX: NOISE @%lu", (unsigned long)s_rxBaud);
        else snprintf(rx, sizeof rx, "RX: NOTHING ON GPIO%d", SKY_RX_PIN);
    }
#endif
    if (feed[0] && rx[0]) snprintf(out, cap, "%s | %s", feed, rx);
    else snprintf(out, cap, "%s", feed[0] ? feed : rx);
}

bool takeAlert(char* head, size_t headCap, char* sub, size_t subCap, uint32_t now) {
    if (s_source == Sky::Source::OFF && !s_demo) return false;
    if (s_lastAlertMs && now - s_lastAlertMs < 60000) return false;
    lock();
    const bool got = Sky::takeAlert(head, headCap, sub, subCap);
    unlock();
    if (got) s_lastAlertMs = now;
    return got;
}

bool console(const char* line) {
    if (strncasecmp(line, "SKY", 3) != 0 || (line[3] && line[3] != ' ')) return false;
    const char* a = line[3] ? line + 4 : "";
    if (!strncasecmp(a, "HOME OFF", 8)) {
        s_homeSaved = false; Sky::clearHome(); save();
        Serial.println("[sky] home forgotten");
    } else if (!strncasecmp(a, "HOME ", 5)) {
        const double la = atof(a + 5);
        const char* sp = strchr(a + 5, ' ');
        if (!sp) { Serial.println("[sky] SKY HOME lat lon"); return true; }
        const double lo = atof(sp + 1);
        if (la < -90 || la > 90 || lo < -180 || lo > 180) { Serial.println("[sky] that is not a place"); return true; }
        s_homeSaved = true;
        s_homeLat7 = (int32_t)lround(la * 1e7); s_homeLon7 = (int32_t)lround(lo * 1e7);
        Sky::setHome(la, lo);
        save();
        Serial.printf("[sky] home set: %.4f %.4f\n", la, lo);
    } else if (!strncasecmp(a, "SOURCE ", 7)) {
        const char* v = a + 7;
        Sky::Source s = !strcasecmp(v, "WIFI") ? Sky::Source::WIFI : !strcasecmp(v, "RX") || !strcasecmp(v, "RECEIVER") ? Sky::Source::RECEIVER
                      : !strcasecmp(v, "BOTH") ? Sky::Source::BOTH : Sky::Source::OFF;
        if (Sky::usesReceiver(s) && !receiverBuilt()) { Serial.println("[sky] this board has no receiver port"); return true; }
        s_source = s; save(); applyReceiver();
        Serial.printf("[sky] source %s\n", Sky::sourceName(s));
    } else if (!strncasecmp(a, "RANGE ", 6)) {
        const int r = atoi(a + 6);
        if (r >= 1 && r <= 250) { s_range = (uint16_t)r; s_nextFetchMs = 0; save(); }
        Serial.printf("[sky] range %u nm\n", (unsigned)s_range);
    } else if (!strncasecmp(a, "FEED ", 5)) {
        const char* v = a + 5;
        if (strncasecmp(v, "http://", 7) && strncasecmp(v, "https://", 8)) { Serial.println("[sky] SKY FEED http://... or https://..."); return true; }
        strncpy(s_feed, v, sizeof s_feed - 1); s_feed[sizeof s_feed - 1] = 0;
        save();
        Serial.printf("[sky] feed %s\n", s_feed);
    } else if (!strncasecmp(a, "BAUD ", 5)) {
        s_baud = (uint32_t)atol(a + 5);
        save();
#if SKY_RX_ON
        if (s_rxOn) { rxStop(); rxStart(); }
#endif
        Serial.printf("[sky] receiver baud %s\n", s_baud ? a + 5 : "search");
    } else if (!strcasecmp(a, "OPEN")) {
        s_openReq = true;
    } else if (!strcasecmp(a, "DEMO")) {
        s_demo = !s_demo;
        if (!s_demo) { lock(); Sky::clear(); unlock(); }
        Serial.printf("[sky] demo %s\n", s_demo ? "on" : "off");
    } else {
        double la = 0, lo = 0;
        const bool h = Sky::home(la, lo);
        char st[96];
        statusLine(st, sizeof st, millis());
        Serial.printf("[sky] source %s, range %u nm, home %s%.4f %.4f, feed %s, %u aircraft, rx good %lu bad %lu\n[sky] %s\n",
                      Sky::sourceName(s_source), (unsigned)s_range, h ? "" : "(none) ", la, lo, s_feed,
                      (unsigned)Sky::count(), (unsigned long)Sky::rxGood(), (unsigned long)Sky::rxBad(), st);
    }
    return true;
}

bool takeOpenRequest() { const bool r = s_openReq; s_openReq = false; return r; }

// Made-up traffic: an airliner crossing, a helicopter circling low, a
// military transport, a light aircraft, positions moving with the clock.
void demo(uint32_t now) {
    double hl, ho;
    if (!Sky::home(hl, ho)) { Sky::setHome(40.7128, -74.0060); Sky::home(hl, ho); }
    static uint32_t last = 0;
    if (last && now - last < 1000) return;
    last = now;
    const double t = now / 1000.0;
    const double nmLat = 1.0 / 60.0, nmLon = 1.0 / (60.0 * cos(hl * 3.14159265 / 180.0));
    struct D { uint32_t icao; const char* call; const char* type; const char* cat; int alt; int gs; uint8_t db; };
    static const D DS[] = {
        { 0xA4B2C1, "DAL1287", "A321", "A3", 31000, 450, 0 },
        { 0xA1B2C3, "N911PD",  "EC35", "A7", 1100,  95, 2 },
        { 0xAE07E2, "RCH874",  "C17",  "A5", 8500,  280, 1 },
        { 0xA8F001, "N4521K",  "C172", "A1", 3200,  105, 0 },
        { 0xABCD12, "UAL402",  "B738", "A3", 12500, 310, 0 },
    };
    lock();
    for (uint8_t i = 0; i < sizeof DS / sizeof DS[0]; i++) {
        const D& d = DS[i];
        double x, y, trk;   // nm east/north of home
        switch (i) {
            case 0: x = -20 + fmod(t * 0.125, 40); y = 6; trk = 90; break;
            case 1: { const double a = t * 0.05; x = 1.2 * cos(a); y = 1.2 * sin(a); trk = fmod(360 + 90 - a * 57.3 + 90, 360); break; }
            case 2: x = 8; y = 18 - fmod(t * 0.078, 36); trk = 180; break;
            case 3: x = -5 + fmod(t * 0.03, 10); y = -4; trk = 90; break;
            default: x = 12 - fmod(t * 0.086, 24); y = -12 + fmod(t * 0.086, 24); trk = 315; break;
        }
        Sky::Aircraft* a = Sky::upsert(d.icao, now);
        strncpy(a->call, d.call, sizeof a->call - 1);
        strncpy(a->type, d.type, sizeof a->type - 1);
        strncpy(a->cat, d.cat, sizeof a->cat - 1);
        a->altFt = d.alt; a->gsKt = (uint16_t)d.gs; a->track = (int16_t)trk; a->dbFlags = d.db; a->src = 1;
        Sky::setPosition(*a, hl + y * nmLat, ho + x * nmLon);
    }
    Sky::sort();
    unlock();
}

}  // namespace SkyLink

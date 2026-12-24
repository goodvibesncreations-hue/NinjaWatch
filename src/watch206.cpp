// Waveshare ESP32-S3-Touch-AMOLED-2.06 watch -- see include/watch206.h.
//
// Pins, from Waveshare's documentation for the board (the same ones
// Critterlink's watch build has run on since 2026-12):
//   Screen QSPI: data 4, 5, 6, 7; clock 11; CS 12; reset 8; tearing sync 13
//   Shared I2C:  SDA 15, SCL 14 -- touch FT3168 0x38 (int 38, reset 9),
//                AXP2101 0x34, PCF85063 0x51, QMI8658 0x6B, ES8311 0x18
#if defined(WATCH206)
#include "watch206.h"
#include "frame_push.h"
#include "clock.h"
#include "settings.h"
#include <Arduino.h>
#include <Preferences.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_heap_caps.h>
#define LGFX_USE_V1
#include <LovyanGFX.hpp>

#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION "dev"
#endif

namespace Watch206 {
namespace {
constexpr int FACE_W = 410, FACE_H = 502;
constexpr int APP_W = 320, APP_H = 240;    // the app's landscape screen
constexpr int OUT_H = 307;                 // 240 x 410/320
constexpr int TOP = 97;                    // the clock band
constexpr int LOW_Y = TOP + OUT_H;         // 404: the switch band
constexpr int LOW_H = FACE_H - LOW_Y;      // 98
constexpr int ROWS = 16;                   // face rows per push
constexpr int I2C_PORT = 0;
constexpr uint8_t AXP = 0x34;
constexpr uint32_t I2C_HZ = 400000;

// The library's own set-up sends everything straight after the reset. The
// chip is still loading its settings for ~0.1 s then and can undo some of
// ours; undoing 0xC4 left Critterlink's screen white. The same list, with the
// pauses the chip needs (Critterlink, src/display_watch.h).
class Amoled : public lgfx::Panel_CO5300 {
    const uint8_t* getInitCommands(uint8_t listno) const override {
        static constexpr uint8_t list[] = {
            0xFE, 0x81, 0x00, 120,
            0x11, 0x80, 130,
            0xFE, 1, 0x00, 0xC4, 1, 0x80, 0x3A, 1, 0x55, 0x35, 1, 0x00, 0x53, 1, 0x20, 0x63, 1, 0xFF,
            0x2A, 4, 0x00, 0x16, 0x01, 0xAF, 0x2B, 4, 0x00, 0x00, 0x01, 0xF5,
            0x51, 1, 0x00, 0x29, 0x80, 20,
            0xFF, 0xFF};
        return listno ? nullptr : list;
    }
};

class Face : public lgfx::LGFX_Device {
    lgfx::Bus_SPI bus;
    Amoled panel;
    lgfx::Touch_FT5x06 touch;   // the FT3168 speaks the same register map
public:
    Face() {
        auto b = bus.config();
        b.spi_host = SPI2_HOST;
        b.spi_mode = 0;
        b.freq_write = 75000000;
        b.freq_read = 20000000;
        b.pin_sclk = 11;
        b.pin_io0 = 4; b.pin_io1 = 5; b.pin_io2 = 6; b.pin_io3 = 7;
        b.dma_channel = SPI_DMA_CH_AUTO;
        bus.config(b);
        panel.setBus(&bus);
        auto p = panel.config();
        p.pin_cs = 12;
        p.pin_rst = 8;
        p.memory_width = p.panel_width = FACE_W;
        p.memory_height = p.panel_height = FACE_H;
        p.offset_x = 22;
        p.offset_y = 0;
        p.readable = false;
        panel.config(p);
        auto t = touch.config();
        t.i2c_port = I2C_PORT;
        t.i2c_addr = 0x38;
        t.pin_sda = 15; t.pin_scl = 14;
        t.pin_int = 38; t.pin_rst = 9;
        t.freq = I2C_HZ;
        t.x_min = 0; t.x_max = FACE_W - 1;
        t.y_min = 0; t.y_max = FACE_H - 1;
        t.bus_shared = true;
        touch.config(t);
        panel.setTouch(&touch);
        setPanel(&panel);
    }
};
Face face;

bool up = false;
uint16_t* shadow = nullptr;            // 320 x 240, wire-order RGB565, landscape
uint16_t* out = nullptr;               // ROWS face rows
int16_t srcX[FACE_W];
int16_t winX = 0, winY = 0, winW = 0, winR = 0, winB = 0;
int16_t dirty0 = APP_H, dirty1 = -1;   // logical rows waiting to go out
uint8_t bright = 160, brightSent = 255;

// ---- the battery, read from loop() and kept for the bands ----------------
int8_t  batPct = -1;
bool    batCharging = false, batUsb = false;
uint16_t batMv = 0;
uint32_t batAt = 0;

// ---- the bands --------------------------------------------------------------
lgfx::LGFX_Sprite* band = nullptr;
char    shownTop[40] = "";
char    shownLow[40] = "";
bool    lowArmed = false;
uint32_t armedAt = 0;
bool    touchDown = false, bandDown = false;
int16_t bandTapX = -1, bandTapY = -1;

// ---- the other program --------------------------------------------------------
const esp_partition_t* other = nullptr;
bool otherLooked = false;

inline uint16_t wireOf(uint16_t c) { return (uint16_t)((c >> 8) | (c << 8)); }

void pushBrightness() {
    if (!up || bright == brightSent) return;
    face.setBrightness(bright);
    brightSent = bright;
}

// Logical rows [r0, r1] of the shadow, scaled, out to the face.
void present(int r0, int r1) {
    if (!up || !shadow || r1 < r0) return;
    if (r0 < 0) r0 = 0;
    if (r1 > APP_H - 1) r1 = APP_H - 1;
    int y0 = (r0 * OUT_H + APP_H - 1) / APP_H;        // first face row reading r0
    int y1 = ((r1 + 1) * OUT_H - 1) / APP_H;          // last face row reading r1
    if (y1 > OUT_H - 1) y1 = OUT_H - 1;
    face.startWrite();
    for (int y = y0; y <= y1; y += ROWS) {
        const int n = (y1 - y + 1) < ROWS ? (y1 - y + 1) : ROWS;
        for (int r = 0; r < n; r++) {
            const uint16_t* line = shadow + (size_t)((y + r) * APP_H / OUT_H) * APP_W;
            uint16_t* o = out + r * FACE_W;
            for (int x = 0; x < FACE_W; x++) o[x] = line[srcX[x]];
        }
        face.pushImage(0, TOP + y, FACE_W, n, reinterpret_cast<const lgfx::swap565_t*>(out));
    }
    face.endWrite();
}

void flushDirty() {
    if (dirty1 >= dirty0) present(dirty0, dirty1);
    dirty0 = APP_H; dirty1 = -1;
}

void markDirty(int a, int b) {
    if (a < dirty0) dirty0 = a;
    if (b > dirty1) dirty1 = b;
}

// ---- the AXP2101 --------------------------------------------------------------
bool axpRead(uint8_t reg, uint8_t& v) {
    auto r = lgfx::i2c::readRegister8(I2C_PORT, AXP, reg, I2C_HZ);
    if (!r.has_value()) return false;
    v = r.value();
    return true;
}
void axpWrite(uint8_t reg, uint8_t v) { lgfx::i2c::writeRegister8(I2C_PORT, AXP, reg, v, 0, I2C_HZ); }

void readBattery() {
    static bool ready = false;
    if (!ready) {   // fuel gauge, battery detection and the voltage reading on
        lgfx::i2c::bitOn(I2C_PORT, AXP, 0x18, 1 << 3, I2C_HZ);
        lgfx::i2c::bitOn(I2C_PORT, AXP, 0x68, 1 << 0, I2C_HZ);
        lgfx::i2c::bitOn(I2C_PORT, AXP, 0x30, 1 << 0, I2C_HZ);
        ready = true;
    }
    uint8_t s1, s2, pc, hi, lo;
    batPct = -1; batCharging = batUsb = false;
    if (!axpRead(0x00, s1) || !axpRead(0x01, s2)) return;
    batUsb = (s1 & (1 << 5)) && !(s2 & (1 << 3));
    batCharging = (s2 >> 5) == 0x01;
    if (!(s1 & (1 << 3))) return;   // no cell
    if (axpRead(0xA4, pc) && pc <= 100) batPct = (int8_t)pc;
    if (axpRead(0x34, hi) && axpRead(0x35, lo)) batMv = (uint16_t)(((hi & 0x3F) << 8) | lo);
}

// ---- the other program's slot --------------------------------------------------
bool holdsProgram(const esp_partition_t* p) {
    esp_app_desc_t d;
    return p && esp_ota_get_partition_description(p, &d) == ESP_OK;
}

// Critterlink notes the slot it last ran from ("nwswitch"/"cl", the same
// shared NVS both programs use). Before a Critterlink that does, the first
// of its two slots that holds a program.
void lookForOther() {
    otherLooked = true;
    other = nullptr;
    char label[17] = "";
    Preferences p;
    if (p.begin("nwswitch", false)) {
        p.getString("cl", label, sizeof label);
        const esp_partition_t* run = esp_ota_get_running_partition();
        if (run) p.putString("nw", run->label);   // for Critterlink's switch back
        p.end();
    }
    if (label[0] && (strcmp(label, "app0") == 0 || strcmp(label, "app1") == 0)) {
        const esp_partition_t* q = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, label);
        if (holdsProgram(q)) { other = q; return; }
    }
    for (const char* l : {"app0", "app1"}) {
        const esp_partition_t* q = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, l);
        if (holdsProgram(q)) { other = q; return; }
    }
}

void switchNow() {
    if (!other) return;
    Serial.printf("[watch] switching to Critterlink in %s\n", other->label);
    if (esp_ota_set_boot_partition(other) != ESP_OK) {
        Serial.println("[watch] could not select Critterlink's slot");
        lowArmed = false;
        return;
    }
    FramePush::asyncWait();
    FramePush::busLock();
    if (band) {
        band->fillScreen(0);
        band->setTextDatum(lgfx::middle_center);
        band->setFont(&lgfx::fonts::Font4);
        band->setTextColor(0xFFE0);
        band->drawString("OPENING CRITTERLINK", FACE_W / 2, LOW_H / 2);
        face.pushImage(0, LOW_Y, FACE_W, LOW_H, reinterpret_cast<const lgfx::swap565_t*>(band->getBuffer()));
    }
    FramePush::busUnlock();
    delay(300);
    ESP.restart();
}

// ---- drawing the bands -------------------------------------------------------
void drawTop() {
    char tm[16] = "--:--";
    bool pm = false;
    const bool twelve = !Settings::clock24Hour();
    if (Clock::isSet() && Clock::trusted()) Clock::formatTime(tm, sizeof tm, twelve, &pm);
    char bat[12] = "";
    if (batPct >= 0) snprintf(bat, sizeof bat, "%d%%%s", batPct, batCharging ? "+" : "");
    else if (batUsb) snprintf(bat, sizeof bat, "USB");
    char key[40];
    snprintf(key, sizeof key, "%s|%d|%s", tm, (int)pm, bat);
    if (strcmp(key, shownTop) == 0) return;
    strncpy(shownTop, key, sizeof shownTop - 1);
    band->fillScreen(0);
    band->setTextDatum(lgfx::middle_center);
    band->setFont(&lgfx::fonts::Font7);
    band->setTextColor(0xFFFF);
    band->drawString(tm, FACE_W / 2, 52);
    if (twelve && strcmp(tm, "--:--") != 0) {
        band->setFont(&lgfx::fonts::Font2);
        band->setTextDatum(lgfx::middle_left);
        band->drawString(pm ? "PM" : "AM", FACE_W / 2 + 112, 70);
    }
    if (bat[0]) {
        band->setFont(&lgfx::fonts::Font2);
        band->setTextDatum(lgfx::top_center);
        band->setTextColor(batPct >= 0 && batPct < 20 && !batCharging ? 0xF800 : 0x07E0);
        band->drawString(bat, FACE_W / 2, 6);
    }
    face.pushImage(0, 0, FACE_W, TOP, reinterpret_cast<const lgfx::swap565_t*>(band->getBuffer()));
}

constexpr int PILL_X = 70, PILL_Y = 14, PILL_W = FACE_W - 140, PILL_H = 46;

void drawLow() {
    char key[40];
    snprintf(key, sizeof key, "%d|%d", other ? 1 : 0, (int)lowArmed);
    if (strcmp(key, shownLow) == 0) return;
    strncpy(shownLow, key, sizeof shownLow - 1);
    band->fillScreen(0);
    band->setTextDatum(lgfx::middle_center);
    if (other) {
        const uint16_t edge = lowArmed ? 0xFFE0 : 0x07E0;
        band->fillRoundRect(PILL_X, PILL_Y, PILL_W, PILL_H, PILL_H / 2, lowArmed ? 0x3180 : 0x0120);
        band->drawRoundRect(PILL_X, PILL_Y, PILL_W, PILL_H, PILL_H / 2, edge);
        band->setFont(&lgfx::fonts::Font4);
        band->setTextColor(edge);
        band->drawString(lowArmed ? "TAP AGAIN" : "CRITTERLINK  >", FACE_W / 2, PILL_Y + PILL_H / 2 + 1);
    }
    band->setFont(&lgfx::fonts::Font2);
    band->setTextColor(0x7BEF);
    char ver[32];
    snprintf(ver, sizeof ver, "NINJAWATCH %s", FIRMWARE_VERSION);
    band->drawString(ver, FACE_W / 2, other ? 80 : LOW_H / 2);
    face.pushImage(0, LOW_Y, FACE_W, LOW_H, reinterpret_cast<const lgfx::swap565_t*>(band->getBuffer()));
}
}  // namespace

bool begin() {
    if (up) return true;
    for (int x = 0; x < FACE_W; x++) srcX[x] = (int16_t)(x * APP_W / FACE_W);
    shadow = (uint16_t*)heap_caps_calloc((size_t)APP_W * APP_H, 2, MALLOC_CAP_SPIRAM);
    out = (uint16_t*)heap_caps_malloc((size_t)FACE_W * ROWS * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!shadow || !out) { Serial.println("[watch] no memory for the screen"); return false; }
    up = face.init();
    if (!up) { Serial.println("[watch] CO5300 init failed"); return false; }
    face.setRotation(0);
    face.fillScreen(0);
    brightSent = 255;
    pushBrightness();
    band = new lgfx::LGFX_Sprite(&face);
    band->setColorDepth(16);
    band->setPsram(true);
    if (!band->createSprite(FACE_W, LOW_H)) { delete band; band = nullptr; }
    Serial.printf("[watch] CO5300 ready, 410x502, app at 410x%d under a %d-row band\n", OUT_H, TOP);
    return true;
}

bool ready() { return up; }

void backlight(uint8_t duty) {
    // An AMOLED has no backlight: this is the panel's own brightness command,
    // on the QSPI bus, so not while a frame is going out.
    bright = duty;
    if (!up) return;
    FramePush::busLock();
    pushBrightness();
    FramePush::busUnlock();
}

void amp(bool) {}

bool wakePressed(uint32_t now) {
    static bool ready = false;
    static uint32_t at = 0;
    constexpr uint8_t PRESS = 1 << 1;
    if (now - at < 40) return false;
    at = now;
    if (!ready) {
        ready = lgfx::i2c::bitOn(I2C_PORT, AXP, 0x41, PRESS, I2C_HZ).has_value();
        axpWrite(0x49, PRESS);   // forget the press that switched it on
        return false;
    }
    uint8_t s;
    if (!axpRead(0x49, s) || !(s & PRESS)) return false;
    axpWrite(0x49, PRESS);       // a 1 clears it
    return true;
}

uint16_t batteryMv() { return batMv; }

void sleep() {
    if (!up) return;
    face.setBrightness(0);
    face.sleep();
}

void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) {
    if (!up || !shadow) return;
    // Virtual portrait (x across 240, y down 320) to the landscape picture:
    // logical column = y, logical row = 239 - x.
    int lx0 = y, lx1 = y + h - 1, ly0 = APP_H - (x + w), ly1 = APP_H - 1 - x;
    if (lx0 < 0) lx0 = 0;
    if (ly0 < 0) ly0 = 0;
    if (lx1 > APP_W - 1) lx1 = APP_W - 1;
    if (ly1 > APP_H - 1) ly1 = APP_H - 1;
    if (lx1 < lx0 || ly1 < ly0) return;
    const uint16_t c = wireOf(color);
    for (int ly = ly0; ly <= ly1; ly++) {
        uint16_t* d = shadow + (size_t)ly * APP_W;
        for (int lx = lx0; lx <= lx1; lx++) d[lx] = c;
    }
    present(ly0, ly1);
}

void invert(bool) {}      // an AMOLED is never inverted; INVERT does nothing here
void colorOrder(bool) {}

void setWindow(int16_t x, int16_t y, int16_t right, int16_t bottom) {
    winX = x; winY = y; winR = right; winB = bottom;
    winW = right - x + 1;
}

bool queuePixels(const uint16_t* wire, size_t count, bool) {
    if (!up || !shadow || winW <= 0 || count % winW) return false;
    const int rows = (int)(count / winW);
    // Chunk row i is virtual row winY+i = logical column lx; chunk column j is
    // virtual column winX+j = logical row 239-(winX+j). Walk by logical row so
    // the writes into PSRAM run along a line.
    for (int j = 0; j < winW; j++) {
        const int ly = APP_H - 1 - (winX + j);
        if (ly < 0 || ly >= APP_H) continue;
        uint16_t* d = shadow + (size_t)ly * APP_W;
        const uint16_t* s = wire + j;
        for (int i = 0; i < rows; i++) {
            const int lx = winY + i;
            if (lx >= 0 && lx < APP_W) d[lx] = s[(size_t)i * winW];
        }
    }
    markDirty(APP_H - 1 - winR, APP_H - 1 - winX);
    winY += rows;
    return true;
}

void wait() { flushDirty(); pushBrightness(); }

void pushFallback(const uint8_t* rgb332, int width, int height) {
    if (!up || !shadow || !rgb332 || width != APP_W || height != APP_H) return;
    for (int i = 0; i < APP_W * APP_H; i++) {
        const uint8_t c = rgb332[i];
        const uint16_t r = (c >> 5) & 7, g = (c >> 2) & 7, b = c & 3;
        const uint16_t v = (uint16_t)(((r * 31 / 7) << 11) | ((g * 63 / 7) << 5) | (b * 31 / 3));
        shadow[i] = wireOf(v);
    }
    present(0, APP_H - 1);
}

bool touchBegin() {
    // The touch chip came up with the panel in face.init(). It answers or not.
    lgfx::touch_point_t tp;
    face.getTouch(&tp, 1);
    return up && lgfx::i2c::readRegister8(I2C_PORT, 0x38, 0xA3, I2C_HZ).has_value();
}

bool readTouch(uint16_t& x, uint16_t& y) {
    if (!up) return false;
    lgfx::touch_point_t tp;
    if (!face.getTouch(&tp, 1)) { touchDown = bandDown = false; return false; }
    if (tp.y < TOP || tp.y >= LOW_Y) {
        // On a band: the watch's own button, not the app's.
        if (!bandDown && !touchDown) { bandTapX = tp.x; bandTapY = tp.y; }
        bandDown = true;
        return false;
    }
    if (bandDown) return false;   // a finger that started on a band stays the band's
    touchDown = true;
    const int lx = tp.x * APP_W / FACE_W;
    const int ly = (tp.y - TOP) * APP_H / OUT_H;
    // Landscape point to the virtual portrait panel (touch_fit's rotation 1).
    x = (uint16_t)(APP_H - 1 - (ly < APP_H ? ly : APP_H - 1));
    y = (uint16_t)(lx < APP_W ? lx : APP_W - 1);
    return true;
}

void poll(uint32_t now) {
    if (!up) return;
    if (!otherLooked) lookForOther();
    if (batAt == 0 || now - batAt > 15000) { readBattery(); batAt = now ? now : 1; }
    if (bandTapY >= 0) {
        const int tx = bandTapX, ty = bandTapY;
        bandTapX = bandTapY = -1;
        if (other && ty >= LOW_Y + PILL_Y - 10 && ty < LOW_Y + PILL_Y + PILL_H + 10 &&
            tx >= PILL_X - 10 && tx < PILL_X + PILL_W + 10) {
            if (lowArmed) { switchNow(); return; }
            lowArmed = true;
            armedAt = now;
        }
    }
    if (lowArmed && now - armedAt > 4000) lowArmed = false;
    if (!band || FramePush::pushHoldsBus()) return;
    static uint32_t drawnAt = 0;
    if (now - drawnAt < 250) return;
    drawnAt = now;
    FramePush::busLock();
    drawTop();
    drawLow();
    FramePush::busUnlock();
}

bool battery(uint8_t& pct, bool& charging) {
    if (batPct < 0) return false;
    pct = (uint8_t)batPct;
    charging = batCharging;
    return true;
}

void batteryLine(char* o, size_t n) {
    if (batPct < 0) { snprintf(o, n, batUsb ? "USB, NO CELL" : "NONE"); return; }
    snprintf(o, n, "%d%% %u.%02uV%s", batPct, (unsigned)(batMv / 1000), (unsigned)(batMv % 1000 / 10),
             batCharging ? "+" : "");
}

bool otherInstalled() {
    if (!otherLooked) lookForOther();
    return other != nullptr;
}
}  // namespace Watch206
#endif

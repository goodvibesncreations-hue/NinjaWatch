// Waveshare ESP32-S3-Touch-AMOLED-2.06 watch -- see include/watch206.h.
// Updates over WiFi: signed with OTA_SIGNING_KEY (set 2026-12-24).
//
// Pins, from Waveshare's documentation for the board (the same ones
// Critterlink's watch build has run on since 2026-12):
//   Screen QSPI: data 4, 5, 6, 7; clock 11; CS 12; reset 8; tearing sync 13
//   Shared I2C:  SDA 15, SCL 14 -- touch FT3168 0x38 (int 38, reset 9),
//                AXP2101 0x34, PCF85063 0x51, QMI8658 0x6B, ES8311 0x18
#if defined(WATCH206)
#include "watch206.h"
#include "frame_push.h"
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
// The app runs upright, 240 x 320 (rotation 0), scaled into a safe rectangle
// that clears the screen's rounded corners: 348 x 462, centred, with 31 black
// columns each side and 20 black rows top and bottom. Black is an AMOLED's
// "off", so those margins are invisible -- they just keep the app's own
// edges (the top status bar, the row boxes, the bottom buttons) out of the
// corners, where they were being clipped. The scale (1.45x) still shows the
// app a third larger than the old landscape fit did.
constexpr int APP_W = PANEL_W, APP_H = PANEL_H;
constexpr int OUT_W = 348, OUT_X = (FACE_W - OUT_W) / 2;   // 31
constexpr int OUT_H = 462, OUT_Y = (FACE_H - OUT_H) / 2;   // 20
constexpr int ROWS = 16;                   // face rows per push
constexpr int I2C_PORT = 0;
constexpr uint8_t AXP = 0x34;
constexpr uint32_t I2C_HZ = 400000;
constexpr int VIB_PIN = 18;                // the watch's vibration motor (Critterlink buzzes it)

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
uint16_t* shadow = nullptr;            // 240 x 320, wire-order RGB565, as the app drew it
uint16_t* out = nullptr;               // ROWS face rows
int16_t srcX[FACE_W];                  // -1: the black side columns
int16_t winX = 0, winY = 0, winW = 0;
int16_t dirty0 = APP_H, dirty1 = -1;   // app rows waiting to go out
uint8_t bright = 160, brightSent = 255;

int8_t  batPct = -1;
bool    batCharging = false, batUsb = false;
uint16_t batMv = 0;
uint32_t batAt = 0;

const esp_partition_t* other = nullptr;
bool otherLooked = false;

inline uint16_t wireOf(uint16_t c) { return (uint16_t)((c >> 8) | (c << 8)); }

void pushBrightness() {
    if (!up || bright == brightSent) return;
    face.setBrightness(bright);
    brightSent = bright;
}

// App rows [r0, r1], scaled into the safe rectangle, out to the face in whole
// 410-pixel rows. Face rows outside [OUT_Y, OUT_Y+OUT_H) stay black (begin()
// cleared the screen once, and nothing writes there after).
void present(int r0, int r1) {
    if (!up || !shadow || r1 < r0) return;
    if (r0 < 0) r0 = 0;
    if (r1 > APP_H - 1) r1 = APP_H - 1;
    int y0 = OUT_Y + (r0 * OUT_H + APP_H - 1) / APP_H;      // first face row reading r0
    int y1 = OUT_Y + ((r1 + 1) * OUT_H - 1) / APP_H;        // last face row reading r1
    if (y1 > OUT_Y + OUT_H - 1) y1 = OUT_Y + OUT_H - 1;
    face.startWrite();
    for (int y = y0; y <= y1; y += ROWS) {
        const int n = (y1 - y + 1) < ROWS ? (y1 - y + 1) : ROWS;
        for (int r = 0; r < n; r++) {
            const uint16_t* line = shadow + (size_t)((y + r - OUT_Y) * APP_H / OUT_H) * APP_W;
            uint16_t* o = out + r * FACE_W;
            for (int x = 0; x < FACE_W; x++) o[x] = srcX[x] < 0 ? 0 : line[srcX[x]];
        }
        face.pushImage(0, y, FACE_W, n, reinterpret_cast<const lgfx::swap565_t*>(out));
    }
    face.endWrite();
}

void flushDirty() {
    if (dirty1 >= dirty0) present(dirty0, dirty1);
    dirty0 = APP_H; dirty1 = -1;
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
        return;
    }
    FramePush::asyncWait();
    delay(100);
    ESP.restart();
}

// Three quick clicks of BOOT (GPIO0, the side button): Critterlink. Watched
// here as well as by the app's own BOOT handling, which still sees each click.
void bootClicks(uint32_t now) {
    static bool was = false;
    static uint32_t downAt = 0, lastAt = 0;
    static uint8_t clicks = 0;
    const bool down = digitalRead(0) == LOW;
    if (down && !was) downAt = now;
    if (!down && was) {
        const uint32_t held = now - downAt;
        if (held > 30 && held < 600) {
            clicks = (now - lastAt < 600) ? clicks + 1 : 1;
            lastAt = now;
            if (clicks >= 3) {
                clicks = 0;
                if (other) switchNow();
                else Serial.println("[watch] three clicks, but Critterlink isn't installed");
            }
        } else {
            clicks = 0;
        }
    }
    was = down;
}
}  // namespace

bool begin() {
    if (up) return true;
    // The motor first: after Critterlink restarts into here its pin floats,
    // and a floating pin runs the motor until something drives it low.
    pinMode(VIB_PIN, OUTPUT);
    digitalWrite(VIB_PIN, LOW);
    pinMode(0, INPUT_PULLUP);   // BOOT: three clicks open Critterlink
    for (int x = 0; x < FACE_W; x++)
        srcX[x] = (x < OUT_X || x >= OUT_X + OUT_W) ? -1 : (int16_t)((x - OUT_X) * APP_W / OUT_W);
    shadow = (uint16_t*)heap_caps_calloc((size_t)APP_W * APP_H, 2, MALLOC_CAP_SPIRAM);
    out = (uint16_t*)heap_caps_malloc((size_t)FACE_W * ROWS * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!shadow || !out) { Serial.println("[watch] no memory for the screen"); return false; }
    up = face.init();
    if (!up) { Serial.println("[watch] CO5300 init failed"); return false; }
    face.setRotation(0);
    face.fillScreen(0);
    brightSent = 255;
    pushBrightness();
    Serial.printf("[watch] CO5300 ready: app upright %dx%d in a %dx%d safe area\n", APP_W, APP_H, OUT_W, OUT_H);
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
    digitalWrite(VIB_PIN, LOW);
    if (!up) return;
    face.setBrightness(0);
    face.sleep();
}

void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color) {
    if (!up || !shadow) return;
    int x0 = x, x1 = x + w - 1, y0 = y, y1 = y + h - 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > APP_W - 1) x1 = APP_W - 1;
    if (y1 > APP_H - 1) y1 = APP_H - 1;
    if (x1 < x0 || y1 < y0) return;
    const uint16_t c = wireOf(color);
    for (int yy = y0; yy <= y1; yy++) {
        uint16_t* d = shadow + (size_t)yy * APP_W;
        for (int xx = x0; xx <= x1; xx++) d[xx] = c;
    }
    present(y0, y1);
}

void invert(bool) {}      // an AMOLED is never inverted; INVERT does nothing here
void colorOrder(bool) {}

void setWindow(int16_t x, int16_t y, int16_t right, int16_t) {
    winX = x; winY = y;
    winW = right - x + 1;
}

bool queuePixels(const uint16_t* wire, size_t count, bool) {
    if (!up || !shadow || winW <= 0 || count % winW || winX < 0 || winX + winW > APP_W) return false;
    const int rows = (int)(count / winW);
    for (int i = 0; i < rows; i++) {
        const int yy = winY + i;
        if (yy < 0 || yy >= APP_H) continue;
        memcpy(shadow + (size_t)yy * APP_W + winX, wire + (size_t)i * winW, (size_t)winW * 2);
    }
    const int a = winY < 0 ? 0 : winY, b = winY + rows - 1;
    if (a < dirty0) dirty0 = a;
    if (b > dirty1) dirty1 = b > APP_H - 1 ? APP_H - 1 : b;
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
    return up && lgfx::i2c::readRegister8(I2C_PORT, 0x38, 0xA3, I2C_HZ).has_value();
}

bool readTouch(uint16_t& x, uint16_t& y) {
    if (!up) return false;
    lgfx::touch_point_t tp;
    if (!face.getTouch(&tp, 1)) return false;
    // Face pixels to the app's own: a finger on a black margin counts as the
    // nearest edge, where the buttons and the scroll arrows are.
    int ax = (tp.x - OUT_X) * APP_W / OUT_W;
    int ay = (tp.y - OUT_Y) * APP_H / OUT_H;
    if (ax < 0) ax = 0;
    if (ax > APP_W - 1) ax = APP_W - 1;
    if (ay < 0) ay = 0;
    if (ay > APP_H - 1) ay = APP_H - 1;
    x = (uint16_t)ax;
    y = (uint16_t)ay;
    return true;
}

void poll(uint32_t now) {
    if (!up) return;
    if (!otherLooked) lookForOther();
    if (batAt == 0 || now - batAt > 15000) { readBattery(); batAt = now ? now : 1; }
    bootClicks(now);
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

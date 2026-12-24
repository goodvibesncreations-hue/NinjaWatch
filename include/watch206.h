// Waveshare ESP32-S3-Touch-AMOLED-2.06 watch: a 410 x 502 CO5300 AMOLED on a
// four-lane QSPI bus, FT3168 touch, AXP2101 power chip.
//
// The app runs upright here: rotation 0, its 240 x 320 portrait screen (the
// layout a CYD shows when turned on its side), which FramePush and QspiTFT
// send exactly as they would to a 240 x 320 panel. Underneath, each chunk is
// kept in a 240 x 320 picture in PSRAM and sent 1.57 times bigger: 376 x 502,
// the face's full height, in whole 410-pixel rows (the panel only takes even
// columns), with 17 black columns each side. Landscape would fit the face's
// width only, 1.28x.
//
// The same watch can hold Critterlink: partitions_watch206.csv gives each
// program two slots. Three quick clicks of the BOOT side button open
// Critterlink when its slot holds a program (nothing on screen for it).
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace Watch206 {
constexpr int16_t PANEL_W = 240, PANEL_H = 320;   // what FramePush addresses
bool begin();
bool ready();
void backlight(uint8_t duty);
void amp(bool on);
bool wakePressed(uint32_t now);   // the side power button, through the AXP2101
uint16_t batteryMv();
void sleep();
void fillRect(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t color);
void invert(bool on);
void colorOrder(bool swap);
void setWindow(int16_t x, int16_t y, int16_t right, int16_t bottom);
bool queuePixels(const uint16_t* wire, size_t count, bool first);
void wait();
void pushFallback(const uint8_t* rgb332, int width, int height);

// Touch, in the app's own 240 x 320 pixels, ready for the identity touch fit.
bool touchBegin();
bool readTouch(uint16_t& x, uint16_t& y);
// From loop(): the battery reading and BOOT's triple click.
void poll(uint32_t now);
// The battery as the home screen and SYSTEM page want it.
bool battery(uint8_t& pct, bool& charging);
void batteryLine(char* out, size_t n);
// True when Critterlink is installed in its own slots.
bool otherInstalled();
}

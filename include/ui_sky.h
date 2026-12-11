// NinjaWatch — SKY RADAR: the aircraft overhead on a radar scope, with their
// flight paths, and a list of the nearest. Reached from Settings' SKY RADAR
// row. See sky.h for where the aircraft come from.
#pragma once
#include <TFT_eSPI.h>
#include <stdint.h>

enum class SkyTap : uint8_t { NONE, BACK, RANGE, SOURCE, SELECT };

void   uiSkyInit();
void   uiSkyDraw(TFT_eSPI& t, uint32_t now);
SkyTap uiSkyHitTest(int x, int y, int w, int h);

// NinjaWatch — SKY RADAR. See ui_sky.h.
#include "ui_sky.h"
#include "sky.h"
#include "sky_link.h"
#include "theme.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

namespace {

// Laid out by the last draw, for the hit test.
struct Layout {
    int rx = 0, ry = 0, rr = 0;            // radar centre and radius
    int lx = 0, ly = 0, lw = 0, lh = 0;    // the list panel
    int rowY0 = 0, rowH = 10, rows = 0;    // its rows
};
Layout   s_lay;
uint32_t s_selected = 0;                   // ICAO of the tapped aircraft, 0 none
uint32_t s_rowIcao[16] = {};

uint16_t colourFor(const Sky::Aircraft& a) {
    if (a.flags & Sky::F_EMERG) return Theme::RED;
    if (a.flags & Sky::F_MIL)   return Theme::AMBER;
    if (a.flags & Sky::F_GOV)   return Theme::VAPOR_PINK;
    if (a.flags & Sky::F_HELI)  return Theme::VAPOR_YELLOW;
    if (a.flags & Sky::F_LOW)   return Theme::WHITE;
    return Theme::CYAN;
}

char tagFor(const Sky::Aircraft& a) {
    if (a.flags & Sky::F_EMERG) return '!';
    if (a.flags & Sky::F_MIL)   return 'M';
    if (a.flags & Sky::F_GOV)   return 'S';
    if (a.flags & Sky::F_HELI)  return 'H';
    if (a.flags & Sky::F_LOW)   return 'L';
    return ' ';
}

void name(const Sky::Aircraft& a, char* out, size_t cap) {
    if (a.call[0]) snprintf(out, cap, "%s", a.call);
    else           snprintf(out, cap, "%06lX", (unsigned long)a.icao);
}

void altText(const Sky::Aircraft& a, char* out, size_t cap) {
    if (a.ground) snprintf(out, cap, "GND");
    else if (a.altFt == Sky::Aircraft::INT32_MIN_ALT) snprintf(out, cap, "---");
    else if (a.altFt >= 18000) snprintf(out, cap, "FL%03ld", (long)(a.altFt / 100));
    else snprintf(out, cap, "%ld", (long)a.altFt);
}

// Screen position of a point dist nm away on a bearing, or false off the scope.
bool place(float distNm, float brg, float range, int& x, int& y) {
    if (distNm > range * 1.04f) return false;
    const float k = distNm / range * (float)s_lay.rr;
    const float a = brg * 0.0174533f;
    x = s_lay.rx + (int)lroundf(sinf(a) * k);
    y = s_lay.ry - (int)lroundf(cosf(a) * k);
    return true;
}

void printClip(TFT_eSPI& t, int x, int y, const char* s, uint16_t c, int maxW) {
    char buf[64];
    snprintf(buf, sizeof buf, "%s", s);
    size_t n = strlen(buf);
    while (n && t.textWidth(buf) > maxW) buf[--n] = 0;
    t.setTextColor(c, Theme::BG);
    t.setCursor(x, y);
    t.print(buf);
}

// Up to two lines, broken at a space.
int printWrapped(TFT_eSPI& t, int x, int y, const char* s, uint16_t c, int maxW, int lines) {
    char buf[96];
    snprintf(buf, sizeof buf, "%s", s);
    const char* p = buf;
    int used = 0;
    while (*p && used < lines) {
        char line[64];
        size_t n = 0, lastSpace = 0;
        while (p[n] && n < sizeof line - 1) {
            line[n] = p[n]; line[n + 1] = 0;
            if (t.textWidth(line) > maxW) break;
            if (p[n] == ' ') lastSpace = n;
            n++;
        }
        size_t take = n;
        if (p[n] && lastSpace) take = lastSpace;
        line[take] = 0;
        printClip(t, x, y + used * 9, line, c, maxW);
        p += take;
        while (*p == ' ') p++;
        used++;
    }
    return used;
}

void drawPlane(TFT_eSPI& t, int x, int y, int track, uint16_t c, bool big) {
    const float a = (track < 0 ? 0 : track) * 0.0174533f;
    const float L = big ? 7.0f : 5.0f, W = big ? 4.0f : 3.0f;
    const float sx = sinf(a), cx = cosf(a);
    const int tx = x + (int)lroundf(sx * L), ty = y - (int)lroundf(cx * L);
    const int bx = x - (int)lroundf(sx * L * 0.6f), by = y + (int)lroundf(cx * L * 0.6f);
    const int lx = bx + (int)lroundf(cx * W), ly = by + (int)lroundf(sx * W);
    const int rx = bx - (int)lroundf(cx * W), ry = by - (int)lroundf(sx * W);
    if (track < 0) { t.fillCircle(x, y, big ? 3 : 2, c); return; }
    t.fillTriangle(tx, ty, lx, ly, rx, ry, c);
}

void drawRadar(TFT_eSPI& t, uint32_t now, float range) {
    const int cx = s_lay.rx, cy = s_lay.ry, r = s_lay.rr;
    const uint16_t ring = 0x0320;                       // dim green, safe in 8-bit colour
    t.fillCircle(cx, cy, r, Theme::BLACK);
    for (int k = 1; k <= 3; k++) t.drawCircle(cx, cy, r * k / 3, ring);
    t.drawCircle(cx, cy, r, Theme::GREEN);
    t.drawFastHLine(cx - r, cy, 2 * r, ring);
    t.drawFastVLine(cx, cy - r, 2 * r, ring);
    // The sweep, with two fading lines behind it.
    const float sw = (float)(now % 4000) / 4000.0f * 6.2831853f;
    static const uint16_t SWC[3] = { 0x07E0, 0x0480, 0x0260 };
    for (int k = 2; k >= 0; k--) {
        const float a = sw - k * 0.09f;
        t.drawLine(cx, cy, cx + (int)lroundf(sinf(a) * r), cy - (int)lroundf(cosf(a) * r), SWC[k]);
    }
    t.setTextFont(1); t.setTextSize(1);
    t.setTextColor(Theme::GREEN, Theme::BLACK);
    t.setCursor(cx - 2, cy - r + 2); t.print("N");
    char rl[12];
    snprintf(rl, sizeof rl, "%uNM", (unsigned)range);
    t.setTextColor(ring == 0 ? Theme::GREEN : 0x05E0, Theme::BG);
    t.setCursor(cx + r - t.textWidth(rl), cy + r - 6);
    t.print(rl);
    // Home: a small throwing star, the ninja's own position.
    t.fillTriangle(cx - 3, cy, cx + 3, cy, cx, cy - 4, Theme::WHITE);
    t.fillTriangle(cx - 3, cy, cx + 3, cy, cx, cy + 4, Theme::WHITE);
    t.fillTriangle(cx, cy - 3, cx, cy + 3, cx - 4, cy, Theme::WHITE);
    t.fillTriangle(cx, cy - 3, cx, cy + 3, cx + 4, cy, Theme::WHITE);
    t.fillCircle(cx, cy, 1, Theme::BLACK);

    double hl, ho;
    if (!Sky::home(hl, ho)) return;
    // Trails first, so the planes sit on top of every path.
    for (uint8_t i = 0; i < Sky::count(); i++) {
        const Sky::Aircraft& a = Sky::at(i);
        if (!a.hasPos || a.trailN < 2) continue;
        const uint16_t c = colourFor(a);
        int px = 0, py = 0; bool prev = false;
        for (uint8_t k = 0; k < a.trailN; k++) {
            const double la = a.trail[k].lat7 / 1e7, lo = a.trail[k].lon7 / 1e7;
            int x, y;
            const bool on = place(Sky::distanceNm(hl, ho, la, lo), Sky::bearingDeg(hl, ho, la, lo), range, x, y);
            if (on && prev) t.drawLine(px, py, x, y, k + 3 < a.trailN ? (uint16_t)((c >> 1) & 0x7BEF) : c);
            prev = on; px = x; py = y;
        }
    }
    uint8_t labelled = 0;
    for (uint8_t i = 0; i < Sky::count(); i++) {
        const Sky::Aircraft& a = Sky::at(i);
        if (!a.hasPos) continue;
        int x, y;
        if (!place(a.distNm, a.bearing, range, x, y)) continue;
        const bool sel = a.icao == s_selected;
        const uint16_t c = colourFor(a);
        drawPlane(t, x, y, a.track, c, sel);
        if (sel) t.drawCircle(x, y, 9, Theme::WHITE);
        // Labels on the nearest few and on anything notable.
        if ((labelled < 3 || a.flags || sel) && x + 8 < cx + r) {
            char nm[10];
            name(a, nm, sizeof nm);
            t.setTextColor(c, Theme::BLACK);
            t.setCursor(x + 6, y - 3);
            t.print(nm);
            labelled++;
        }
    }
}

void drawDetail(TFT_eSPI& t, const Sky::Aircraft& a, int x, int y, int w, int bottom) {
    char l[48], nm[10], alt[10];
    name(a, nm, sizeof nm);
    altText(a, alt, sizeof alt);
    const uint16_t c = colourFor(a);
    int yy = y;
    auto line = [&](const char* s, uint16_t col) {
        if (yy + 8 > bottom) return;
        printClip(t, x, yy, s, col, w);
        yy += 10;
    };
    snprintf(l, sizeof l, "%s %s", nm, a.type); line(l, c);
    snprintf(l, sizeof l, "ALT %s FT", alt); line(l, Theme::WHITE);
    if (a.vrFpm) { snprintf(l, sizeof l, "%s %ld FPM", a.vrFpm > 0 ? "CLIMB" : "DESCEND", labs((long)a.vrFpm)); line(l, Theme::WHITE); }
    snprintf(l, sizeof l, "SPD %u KT TRK %d", (unsigned)a.gsKt, a.track < 0 ? 0 : a.track); line(l, Theme::WHITE);
    if (a.hasPos && SkyLink::hasHome()) {
        snprintf(l, sizeof l, "%.1f NM %s OF YOU", (double)a.distNm, Sky::compass8(a.bearing)); line(l, Theme::WHITE);
    }
    if (a.squawk) { snprintf(l, sizeof l, "SQUAWK %04u", (unsigned)a.squawk); line(l, a.flags & Sky::F_EMERG ? Theme::RED : Theme::WHITE); }
    snprintf(l, sizeof l, "HEX %06lX%s", (unsigned long)a.icao, a.src == 2 ? " (RX)" : a.src == 3 ? " (RX+WIFI)" : ""); line(l, Theme::VAPOR_PURPLE);
    if (a.flags) {
        l[0] = 0;
        if (a.flags & Sky::F_EMERG) strcat(l, "EMERGENCY ");
        if (a.flags & Sky::F_MIL)   strcat(l, "MILITARY ");
        if (a.flags & Sky::F_GOV)   strcat(l, "SPECIAL ");
        if (a.flags & Sky::F_HELI)  strcat(l, "HELI ");
        if (a.flags & Sky::F_LOW)   strcat(l, "LOW");
        line(l, c);
    }
}

}  // namespace

void uiSkyInit() { s_selected = 0; }

void uiSkyDraw(TFT_eSPI& t, uint32_t now) {
    const int w = t.width(), h = t.height();
    const auto bar = Theme::computeButtonBar(w, h);
    t.fillRect(0, 0, w, h, Theme::BG);
    Theme::drawTitleBar(t, ">> SKY RADAR <<");
    t.setTextFont(1); t.setTextSize(1);
    const int top = Theme::LIST_TOP + 2, bottom = bar.y - 3;
    const float range = SkyLink::rangeNm();
    const bool portrait = h > w;
    if (!portrait) {
        const int d = (bottom - top) < (w * 55 / 100) ? (bottom - top) : (w * 55 / 100);
        s_lay.rr = d / 2 - 1; s_lay.rx = 4 + d / 2; s_lay.ry = top + (bottom - top) / 2;
        s_lay.lx = d + 10; s_lay.ly = top; s_lay.lw = w - s_lay.lx - 4; s_lay.lh = bottom - top;
    } else {
        const int d = (w - 8) < (bottom - top) * 55 / 100 ? (w - 8) : (bottom - top) * 55 / 100;
        s_lay.rr = d / 2 - 1; s_lay.rx = w / 2; s_lay.ry = top + d / 2;
        s_lay.lx = 6; s_lay.ly = top + d + 4; s_lay.lw = w - 12; s_lay.lh = bottom - s_lay.ly;
    }

    SkyLink::lock();
    drawRadar(t, now, range);

    // The panel: status, then the selected aircraft or the nearest list.
    char st[96];
    SkyLink::statusLine(st, sizeof st, now);
    int y = s_lay.ly;
    y += 9 * printWrapped(t, s_lay.lx, y, st, Theme::GREEN, s_lay.lw, 2) + 3;
    t.drawFastHLine(s_lay.lx, y - 2, s_lay.lw, Theme::VAPOR_PURPLE);

    const Sky::Aircraft* sel = s_selected ? Sky::find(s_selected) : nullptr;
    if (s_selected && !sel) s_selected = 0;
    if (sel) {
        drawDetail(t, *sel, s_lay.lx, y, s_lay.lw, s_lay.ly + s_lay.lh);
        s_lay.rows = 0;
    } else {
        char hd[32];
        const uint8_t n = Sky::count(), nb = Sky::notableCount();
        if (nb) snprintf(hd, sizeof hd, "%u AIRCRAFT, %u NOTABLE", (unsigned)n, (unsigned)nb);
        else    snprintf(hd, sizeof hd, "%u AIRCRAFT", (unsigned)n);
        printClip(t, s_lay.lx, y, hd, Theme::CYAN, s_lay.lw);
        y += 11;
        s_lay.rowY0 = y; s_lay.rowH = 10;
        s_lay.rows = (s_lay.ly + s_lay.lh - y) / s_lay.rowH;
        if (s_lay.rows > 16) s_lay.rows = 16;
        if (s_lay.rows > n) s_lay.rows = n;
        for (int i = 0; i < s_lay.rows; i++) {
            const Sky::Aircraft& a = Sky::at((uint8_t)i);
            s_rowIcao[i] = a.icao;
            char nm[10], alt[10], dist[12], row[48];
            name(a, nm, sizeof nm);
            altText(a, alt, sizeof alt);
            if (a.hasPos && SkyLink::hasHome()) snprintf(dist, sizeof dist, "%.0f%s", (double)a.distNm, Sky::compass8(a.bearing));
            else snprintf(dist, sizeof dist, "--");
            snprintf(row, sizeof row, "%c%-8s%6s %s", tagFor(a), nm, alt, dist);
            printClip(t, s_lay.lx, y, row, colourFor(a), s_lay.lw);
            y += s_lay.rowH;
        }
        if (!n) {
            const char* hint = SkyLink::source() == Sky::Source::OFF ? "Tap SOURCE to choose where planes come from."
                             : "Nothing yet. Planes appear as the feed or receiver hears them.";
            printWrapped(t, s_lay.lx, y + 4, hint, Theme::VAPOR_PURPLE, s_lay.lw, 4);
        }
    }
    SkyLink::unlock();

    char rb[16], sb[16];
    snprintf(rb, sizeof rb, "[ %uNM ]", (unsigned)range);
    const Sky::Source src = SkyLink::source();
    snprintf(sb, sizeof sb, "[ %s ]", src == Sky::Source::OFF ? "OFF" : src == Sky::Source::WIFI ? "WIFI" : src == Sky::Source::RECEIVER ? "RX" : "BOTH");
    Theme::drawButton(t, bar.x[0], bar.y, bar.w[0], bar.h, "[ BACK ]", false);
    Theme::drawButton(t, bar.x[1], bar.y, bar.w[1], bar.h, rb, false);
    Theme::drawButton(t, bar.x[2], bar.y, bar.w[2], bar.h, sb, false);
}

SkyTap uiSkyHitTest(int x, int y, int w, int h) {
    const auto bar = Theme::computeButtonBar(w, h);
    if (y >= bar.y) {
        for (int i = 0; i < 3; i++)
            if (x >= bar.x[i] && x < bar.x[i] + bar.w[i])
                return i == 0 ? SkyTap::BACK : i == 1 ? SkyTap::RANGE : SkyTap::SOURCE;
        return SkyTap::NONE;
    }
    // A row of the list: select it. Anywhere else in the panel or on the
    // scope while one is selected: back to the list.
    if (s_lay.rows && x >= s_lay.lx && x < s_lay.lx + s_lay.lw && y >= s_lay.rowY0 &&
        y < s_lay.rowY0 + s_lay.rows * s_lay.rowH) {
        s_selected = s_rowIcao[(y - s_lay.rowY0) / s_lay.rowH];
        return SkyTap::SELECT;
    }
    // On the scope: the plane nearest the finger, within 14 px.
    const int dx0 = x - s_lay.rx, dy0 = y - s_lay.ry;
    if (dx0 * dx0 + dy0 * dy0 <= s_lay.rr * s_lay.rr) {
        uint32_t best = 0; int bestD = 14 * 14;
        const float range = SkyLink::rangeNm();
        SkyLink::lock();
        for (uint8_t i = 0; i < Sky::count(); i++) {
            const Sky::Aircraft& a = Sky::at(i);
            int px, py;
            if (!a.hasPos || !place(a.distNm, a.bearing, range, px, py)) continue;
            const int d = (px - x) * (px - x) + (py - y) * (py - y);
            if (d < bestD) { bestD = d; best = a.icao; }
        }
        SkyLink::unlock();
        s_selected = best;
        return SkyTap::SELECT;
    }
    if (s_selected) { s_selected = 0; return SkyTap::SELECT; }
    return SkyTap::NONE;
}

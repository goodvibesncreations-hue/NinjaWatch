// NinjaWatch — SKY: the aircraft table, the Mode S / SBS decoders and the feed
// parser. See include/sky.h. No hardware in here: sky_link.cpp owns the UART
// and the socket, and test/sky_test.cpp drives everything below.
#include "sky.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <new>

namespace Sky {

namespace {

// Allocated the first time an aircraft arrives, so a board with SKY switched
// off spends nothing on it (24 slots are about 4 KB, and the CYD's free heap
// is counted in tens of KB).
Aircraft* s_ac = nullptr;
Aircraft  s_scratch;            // upsert()'s answer if that allocation ever fails
uint8_t  s_n = 0;
bool ensure() {
    if (!s_ac) s_ac = new (std::nothrow) Aircraft[MAX];
    return s_ac != nullptr;
}
bool     s_home = false;
double   s_homeLat = 0.0, s_homeLon = 0.0;
uint32_t s_rxGood = 0, s_rxBad = 0;

// Alerts: which flags each address has already been announced for. A small
// ring, so an aircraft that left and came back is not announced twice in the
// same quarter hour but the list never grows without bound.
struct Said { uint32_t icao; uint8_t flags; };
constexpr uint8_t SAID_N = 32;
Said     s_said[SAID_N] = {};
uint8_t  s_saidNext = 0;

constexpr double K_PI = 3.14159265358979323846;
inline double rad(double d) { return d * K_PI / 180.0; }
inline double deg(double r) { return r * 180.0 / K_PI; }

void copyTrim(char* out, size_t cap, const char* in, size_t n) {
    size_t k = 0;
    for (size_t i = 0; i < n && k + 1 < cap; i++) {
        const char c = in[i];
        if (!c) break;
        out[k++] = (c >= 32 && c < 127) ? (char)toupper((unsigned char)c) : '?';
    }
    while (k && out[k - 1] == ' ') k--;
    out[k] = '\0';
}

int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

uint32_t bits(const uint8_t* m, unsigned first, unsigned n) {   // first bit 0 = MSB of m[0]
    uint32_t v = 0;
    for (unsigned i = 0; i < n; i++) {
        const unsigned b = first + i;
        v = (v << 1) | ((m[b >> 3] >> (7 - (b & 7))) & 1u);
    }
    return v;
}

double pmod(double a, double b) { double r = fmod(a, b); return r < 0 ? r + b : r; }

}  // namespace

const char* sourceName(Source s) {
    switch (s) {
        case Source::OFF:      return "OFF";
        case Source::WIFI:     return "WIFI FEED";
        case Source::RECEIVER: return "RECEIVER";
        case Source::BOTH:     return "BOTH";
    }
    return "?";
}

// ---- table --------------------------------------------------------------------

void clear() { s_n = 0; if (s_ac) for (uint8_t i = 0; i < MAX; i++) s_ac[i] = Aircraft(); }
uint8_t count() { return s_n; }
const Aircraft& at(uint8_t i) { return (s_ac && i < s_n) ? s_ac[i] : s_scratch; }

Aircraft* find(uint32_t icao) {
    for (uint8_t i = 0; i < s_n; i++) if (s_ac[i].icao == icao) return &s_ac[i];
    return nullptr;
}

Aircraft* upsert(uint32_t icao, uint32_t nowMs) {
    if (Aircraft* a = find(icao)) { a->seenMs = nowMs; return a; }
    if (!ensure()) { s_scratch = Aircraft(); s_scratch.icao = icao; return &s_scratch; }
    uint8_t slot;
    if (s_n < MAX) {
        slot = s_n++;
    } else {
        // Full: the stalest goes, and of equally stale ones the farthest.
        slot = 0;
        for (uint8_t i = 1; i < s_n; i++) {
            const Aircraft& c = s_ac[i];
            const Aircraft& w = s_ac[slot];
            if (c.seenMs < w.seenMs || (c.seenMs == w.seenMs && c.distNm > w.distNm)) slot = i;
        }
    }
    s_ac[slot] = Aircraft();
    s_ac[slot].icao = icao;
    s_ac[slot].seenMs = nowMs;
    return &s_ac[slot];
}

void expire(uint32_t nowMs, uint32_t maxAgeMs) {
    uint8_t k = 0;
    for (uint8_t i = 0; i < s_n; i++) {
        if (nowMs - s_ac[i].seenMs <= maxAgeMs) {
            if (k != i) s_ac[k] = s_ac[i];
            k++;
        }
    }
    for (uint8_t i = k; i < s_n; i++) s_ac[i] = Aircraft();
    s_n = k;
}

void sort() {
    // Insertion sort: 24 entries, already nearly in order from the last pass.
    for (uint8_t i = 1; i < s_n; i++) {
        Aircraft tmp = s_ac[i];
        const float key = tmp.hasPos && s_home ? tmp.distNm : 1e9f;
        int j = i - 1;
        while (j >= 0) {
            const Aircraft& o = s_ac[j];
            const float ok = o.hasPos && s_home ? o.distNm : 1e9f;
            if (ok <= key) break;
            s_ac[j + 1] = s_ac[j];
            j--;
        }
        s_ac[j + 1] = tmp;
    }
}

void setPosition(Aircraft& a, double lat, double lon) {
    if (lat < -90 || lat > 90 || lon < -180 || lon > 180) return;
    const int32_t la = (int32_t)lround(lat * 1e7), lo = (int32_t)lround(lon * 1e7);
    a.lat7 = la; a.lon7 = lo; a.hasPos = true;
    bool add = a.trailN == 0;
    if (!add) {
        const Fix& last = a.trail[a.trailN - 1];
        add = distanceNm(last.lat7 / 1e7, last.lon7 / 1e7, lat, lon) >= 0.15f;
    }
    if (add) {
        if (a.trailN == TRAIL_N) {
            memmove(&a.trail[0], &a.trail[1], sizeof(Fix) * (TRAIL_N - 1));
            a.trailN--;
        }
        a.trail[a.trailN++] = Fix{la, lo};
    }
    derive(a);
}

void derive(Aircraft& a) {
    if (a.hasPos && s_home) {
        const double la = a.lat7 / 1e7, lo = a.lon7 / 1e7;
        a.distNm  = distanceNm(s_homeLat, s_homeLon, la, lo);
        a.bearing = bearingDeg(s_homeLat, s_homeLon, la, lo);
    }
    classify(a);
}

void classify(Aircraft& a) {
    uint8_t f = 0;
    if (a.dbFlags & 0x01) f |= F_MIL;
    if (a.icao >= 0xAE0000 && a.icao <= 0xAFFFFF) f |= F_MIL;   // US military block
    if (a.dbFlags & 0x02) f |= F_GOV;
    if (!strcmp(a.cat, "A7")) f |= F_HELI;
    if (a.squawk == 7500 || a.squawk == 7600 || a.squawk == 7700) f |= F_EMERG;
    if (a.hasPos && s_home && !a.ground && a.altFt != Aircraft::INT32_MIN_ALT &&
        a.altFt < LOW_FT && a.distNm <= LOW_NM) f |= F_LOW;
    a.flags = f;
}

uint8_t notableCount() {
    uint8_t n = 0;
    for (uint8_t i = 0; i < s_n; i++) if (s_ac[i].flags) n++;
    return n;
}

// ---- home -------------------------------------------------------------------

void setHome(double lat, double lon) {
    if (lat < -90 || lat > 90 || lon < -180 || lon > 180) return;
    s_home = true; s_homeLat = lat; s_homeLon = lon;
    for (uint8_t i = 0; i < s_n; i++) derive(s_ac[i]);
}
void clearHome() { s_home = false; }
bool home(double& lat, double& lon) { lat = s_homeLat; lon = s_homeLon; return s_home; }

// ---- alerts -----------------------------------------------------------------

bool takeAlert(char* head, size_t headCap, char* sub, size_t subCap) {
    for (uint8_t i = 0; i < s_n; i++) {
        const Aircraft& a = s_ac[i];
        if (!a.flags) continue;
        Said* said = nullptr;
        for (auto& s : s_said) if (s.icao == a.icao) { said = &s; break; }
        const uint8_t fresh = (uint8_t)(a.flags & ~(said ? said->flags : 0));
        if (!fresh) continue;
        if (!said) { said = &s_said[s_saidNext]; s_saidNext = (uint8_t)((s_saidNext + 1) % SAID_N); *said = Said{a.icao, 0}; }
        said->flags |= a.flags;
        // The most urgent of what is new.
        const char* h = (fresh & F_EMERG) ? "EMERGENCY" : (fresh & F_MIL) ? "MILITARY"
                      : (fresh & F_GOV) ? "SPECIAL" : (fresh & F_HELI) ? "HELICOPTER" : "LOW PASS";
        snprintf(head, headCap, "%s", h);
        char name[12];
        if (a.call[0]) snprintf(name, sizeof name, "%s", a.call);
        else           snprintf(name, sizeof name, "%06lX", (unsigned long)a.icao);
        char alt[20] = "";
        if (a.ground) snprintf(alt, sizeof alt, " GND");
        else if (a.altFt != Aircraft::INT32_MIN_ALT) snprintf(alt, sizeof alt, " %ld FT", (long)a.altFt);
        if (a.hasPos && s_home)
            snprintf(sub, subCap, "%s%s %.1f NM %s", name, alt, (double)a.distNm, compass8(a.bearing));
        else
            snprintf(sub, subCap, "%s%s", name, alt);
        return true;
    }
    return false;
}

// ---- geometry ---------------------------------------------------------------

float distanceNm(double lat1, double lon1, double lat2, double lon2) {
    const double p1 = rad(lat1), p2 = rad(lat2), dp = rad(lat2 - lat1), dl = rad(lon2 - lon1);
    const double h = sin(dp / 2) * sin(dp / 2) + cos(p1) * cos(p2) * sin(dl / 2) * sin(dl / 2);
    return (float)(2.0 * 3440.065 * atan2(sqrt(h), sqrt(1 - h)));
}

float bearingDeg(double lat1, double lon1, double lat2, double lon2) {
    const double p1 = rad(lat1), p2 = rad(lat2), dl = rad(lon2 - lon1);
    const double y = sin(dl) * cos(p2);
    const double x = cos(p1) * sin(p2) - sin(p1) * cos(p2) * cos(dl);
    return (float)pmod(deg(atan2(y, x)), 360.0);
}

const char* compass8(float d) {
    static const char* const N[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
    return N[(int)floorf(fmodf(d + 22.5f + 360.0f, 360.0f) / 45.0f) & 7];
}

// ---- CPR (airborne, 17-bit) ---------------------------------------------------

int cprNL(double lat) {
    lat = fabs(lat);
    if (lat < 1e-9) return 59;
    if (fabs(lat - 87.0) < 1e-9) return 2;
    if (lat > 87.0) return 1;
    const double nz = 15.0;
    const double a = 1.0 - cos(K_PI / (2.0 * nz));
    const double b = cos(K_PI / 180.0 * lat);
    return (int)floor(2.0 * K_PI / acos(1.0 - a / (b * b)));
}

bool cprGlobal(uint32_t latE, uint32_t lonE, uint32_t latO, uint32_t lonO,
               bool oddNewest, double& lat, double& lon) {
    const double S = 131072.0;
    const double le = latE / S, lo = latO / S, ge = lonE / S, go = lonO / S;
    const double dE = 360.0 / 60.0, dO = 360.0 / 59.0;
    const double j = floor(59.0 * le - 60.0 * lo + 0.5);
    double rE = dE * (pmod(j, 60.0) + le);
    double rO = dO * (pmod(j, 59.0) + lo);
    if (rE >= 270.0) rE -= 360.0;
    if (rO >= 270.0) rO -= 360.0;
    if (cprNL(rE) != cprNL(rO)) return false;     // straddling a zone line
    const double r = oddNewest ? rO : rE;
    const int nl = cprNL(r);
    const int ni = oddNewest ? (nl - 1 > 1 ? nl - 1 : 1) : (nl > 1 ? nl : 1);
    const double m = floor(ge * (nl - 1) - go * nl + 0.5);
    double ln = (360.0 / ni) * (pmod(m, ni) + (oddNewest ? go : ge));
    if (ln >= 180.0) ln -= 360.0;
    lat = r; lon = ln;
    return lat >= -90.0 && lat <= 90.0;
}

bool cprLocal(uint32_t latCpr, uint32_t lonCpr, bool odd,
              double refLat, double refLon, double& lat, double& lon) {
    const double S = 131072.0;
    const double lc = latCpr / S, gc = lonCpr / S;
    const double dLat = 360.0 / (odd ? 59.0 : 60.0);
    const double j = floor(refLat / dLat) + floor(pmod(refLat, dLat) / dLat - lc + 0.5);
    const double la = dLat * (j + lc);
    const int nl = cprNL(la) - (odd ? 1 : 0);
    const double dLon = 360.0 / (nl > 1 ? nl : 1);
    const double m = floor(refLon / dLon) + floor(pmod(refLon, dLon) / dLon - gc + 0.5);
    double ln = dLon * (m + gc);
    if (ln >= 180.0) ln -= 360.0;
    lat = la; lon = ln;
    return lat >= -90.0 && lat <= 90.0;
}

// ---- Mode S -------------------------------------------------------------------

uint32_t crc24(const uint8_t* msg, uint8_t len) {
    // Bitwise polynomial division by 0x1FFF409; the remainder over a whole
    // intact DF17 frame (its own parity included) is zero.
    uint32_t r = 0;
    const unsigned nbits = len * 8u;
    for (unsigned i = 0; i < nbits; i++) {
        const uint32_t bit = (msg[i >> 3] >> (7 - (i & 7))) & 1u;
        const uint32_t top = (r >> 23) & 1u;
        r = ((r << 1) | bit) & 0xFFFFFFu;
        if (top) r ^= 0xFFF409u;
    }
    return r;
}

uint32_t rxGood() { return s_rxGood; }
uint32_t rxBad()  { return s_rxBad; }

bool modeS(const uint8_t* m, uint8_t len, uint32_t nowMs) {
    if (len != 14) return false;                  // only extended squitters carry ADS-B
    const uint8_t df = m[0] >> 3;
    if (df != 17 && df != 18) return false;
    if (crc24(m, len) != 0) { s_rxBad++; return false; }
    const uint32_t icao = ((uint32_t)m[1] << 16) | ((uint32_t)m[2] << 8) | m[3];
    const uint8_t tc = m[4] >> 3;
    const uint8_t* me = m + 4;
    Aircraft* a = upsert(icao, nowMs);
    a->src |= 2;
    if (tc >= 1 && tc <= 4) {
        static const char CS[] = "#ABCDEFGHIJKLMNOPQRSTUVWXYZ##### ###############0123456789######";
        char cs[9];
        for (int i = 0; i < 8; i++) {
            const char c = CS[bits(me, 8 + i * 6, 6)];
            cs[i] = c == '#' ? ' ' : c;
        }
        cs[8] = '\0';
        copyTrim(a->call, sizeof a->call, cs, 8);
        // Emitter category: the type code picks the set (A-D), the field the number.
        const uint8_t ca = me[0] & 7;
        if (ca) { a->cat[0] = (char)('A' + (4 - tc)); a->cat[1] = (char)('0' + ca); a->cat[2] = 0; }
        classify(*a);
    } else if (tc >= 9 && tc <= 18) {
        const uint32_t altField = bits(me, 8, 12);
        if (altField & 0x10) {                    // Q bit: 25 ft steps
            const uint32_t n = ((altField & 0xFE0) >> 1) | (altField & 0x0F);
            a->altFt = (int32_t)n * 25 - 1000;
        }
        a->ground = false;
        const bool odd = bits(me, 21, 1);
        const uint32_t latC = bits(me, 22, 17), lonC = bits(me, 39, 17);
        const int k = odd ? 1 : 0;
        a->cprLat[k] = latC; a->cprLon[k] = lonC; a->cprMs[k] = nowMs ? nowMs : 1;
        double lat, lon;
        bool got = false;
        // A pair less than ten seconds apart decodes anywhere on earth...
        if (a->cprMs[0] && a->cprMs[1] &&
            (a->cprMs[0] > a->cprMs[1] ? a->cprMs[0] - a->cprMs[1] : a->cprMs[1] - a->cprMs[0]) < 10000)
            got = cprGlobal(a->cprLat[0], a->cprLon[0], a->cprLat[1], a->cprLon[1], odd, lat, lon);
        // ...and one message alone decodes near a known reference: the
        // aircraft's own last position, or home.
        if (!got && a->hasPos)
            got = cprLocal(latC, lonC, odd, a->lat7 / 1e7, a->lon7 / 1e7, lat, lon);
        else if (!got && s_home)
            got = cprLocal(latC, lonC, odd, s_homeLat, s_homeLon, lat, lon);
        // A jump of more than 20 nm between two fixes is a bad decode, not a plane.
        if (got && a->hasPos && distanceNm(a->lat7 / 1e7, a->lon7 / 1e7, lat, lon) > 20.0f) got = false;
        if (got) setPosition(*a, lat, lon);
        else     classify(*a);
    } else if (tc == 19) {
        const uint8_t st = bits(me, 5, 3);
        if (st == 1 || st == 2) {
            const uint32_t sEw = bits(me, 13, 1), vEw = bits(me, 14, 10);
            const uint32_t sNs = bits(me, 24, 1), vNs = bits(me, 25, 10);
            if (vEw && vNs) {
                const int mul = st == 2 ? 4 : 1;
                const double ew = (sEw ? -1.0 : 1.0) * (double)(vEw - 1) * mul;
                const double ns = (sNs ? -1.0 : 1.0) * (double)(vNs - 1) * mul;
                a->gsKt  = (uint16_t)lround(sqrt(ew * ew + ns * ns));
                a->track = (int16_t)lround(pmod(deg(atan2(ew, ns)), 360.0)) % 360;
            }
            const uint32_t sVr = bits(me, 36, 1), vr = bits(me, 37, 9);
            if (vr) a->vrFpm = (sVr ? -1 : 1) * (int32_t)(vr - 1) * 64;
        }
    } else {
        return true;                              // a squitter we do not read; it was intact
    }
    s_rxGood++;
    return true;
}

namespace {

bool avrLine(const char* p, uint32_t nowMs) {
    // "*<hex>;" or "@<12 hex timestamp><hex>;"
    const bool ts = *p == '@';
    p++;
    if (ts) { for (int i = 0; i < 12; i++) if (hexVal(*p++) < 0) return false; }
    uint8_t m[14];
    uint8_t n = 0;
    while (*p && *p != ';' && n < 14) {
        const int h = hexVal(p[0]), l = p[1] ? hexVal(p[1]) : -1;
        if (h < 0 || l < 0) return false;
        m[n++] = (uint8_t)(h << 4 | l);
        p += 2;
    }
    if (*p != ';') return false;
    if (n != 7 && n != 14) return false;
    return modeS(m, n, nowMs);
}

// SBS-1 (BaseStation) "MSG" lines: comma-separated, already decoded.
//   0 MSG  1 type  4 hex  10 callsign  11 altitude  12 ground speed  13 track
//   14 lat  15 lon  16 vertical rate  17 squawk  ...  21 on ground
bool sbsLine(const char* line, uint32_t nowMs) {
    const char* f[22] = {};
    size_t fl[22] = {};
    uint8_t nf = 0;
    const char* s = line;
    while (nf < 22) {
        const char* e = strchr(s, ',');
        f[nf] = s; fl[nf] = e ? (size_t)(e - s) : strcspn(s, "\r\n");
        nf++;
        if (!e) break;
        s = e + 1;
    }
    if (nf < 11 || fl[0] != 3 || strncmp(f[0], "MSG", 3) != 0) return false;
    if (fl[4] != 6) return false;
    uint32_t icao = 0;
    for (int i = 0; i < 6; i++) { const int h = hexVal(f[4][i]); if (h < 0) return false; icao = icao << 4 | (uint32_t)h; }
    char buf[24];
    auto field = [&](uint8_t i) -> const char* {
        if (i >= nf || !fl[i]) return nullptr;
        const size_t n = fl[i] < sizeof buf - 1 ? fl[i] : sizeof buf - 1;
        memcpy(buf, f[i], n); buf[n] = 0;
        return buf;
    };
    Aircraft* a = upsert(icao, nowMs);
    a->src |= 2;
    if (const char* v = field(10)) copyTrim(a->call, sizeof a->call, v, strlen(v));
    if (const char* v = field(11)) a->altFt = atol(v);
    if (const char* v = field(12)) a->gsKt = (uint16_t)atoi(v);
    if (const char* v = field(13)) a->track = (int16_t)(atoi(v) % 360);
    if (const char* v = field(16)) a->vrFpm = atol(v);
    if (const char* v = field(17)) a->squawk = (uint16_t)atoi(v);
    if (const char* v = field(21)) a->ground = (atoi(v) != 0);
    double lat = 0, lon = 0;
    bool hasLat = false, hasLon = false;
    if (const char* v = field(14)) { lat = atof(v); hasLat = true; }
    if (const char* v = field(15)) { lon = atof(v); hasLon = true; }
    if (hasLat && hasLon) setPosition(*a, lat, lon);
    else classify(*a);
    s_rxGood++;
    return true;
}

}  // namespace

bool rxLine(const char* line, uint32_t nowMs) {
    if (!line) return false;
    while (*line == ' ' || *line == '\t') line++;
    if (*line == '*' || *line == '@') {
        const bool ok = avrLine(line, nowMs);
        if (!ok && strchr(line, ';')) s_rxBad++;
        return ok;
    }
    if (!strncmp(line, "MSG,", 4)) {
        const bool ok = sbsLine(line, nowMs);
        if (!ok) s_rxBad++;
        return ok;
    }
    return false;
}

// ---- the WiFi feed ------------------------------------------------------------

bool feedPath(char* out, size_t cap, uint16_t radiusNm) {
    if (!s_home) return false;
    if (radiusNm < 1) radiusNm = 1;
    if (radiusNm > 250) radiusNm = 250;
    snprintf(out, cap, "/v2/point/%.4f/%.4f/%u", s_homeLat, s_homeLon, (unsigned)radiusNm);
    return true;
}

namespace {

// The value after "key": inside one object, as a pointer to its first byte
// and its length (a string's quotes removed). False when the key is absent.
bool val(const char* o, size_t n, const char* key, const char*& v, size_t& vl, bool& isStr) {
    const size_t kl = strlen(key);
    const char* end = o + n;
    for (const char* p = o; p + kl + 3 < end; p++) {
        if (p[0] != '"' || memcmp(p + 1, key, kl) != 0 || p[1 + kl] != '"') continue;
        // Only a key: a key is followed by a colon.
        const char* q = p + 2 + kl;
        while (q < end && (*q == ' ')) q++;
        if (q >= end || *q != ':') continue;
        q++;
        while (q < end && (*q == ' ')) q++;
        if (q >= end) return false;
        if (*q == '"') {
            const char* s = ++q;
            while (q < end && *q != '"') { if (*q == '\\' && q + 1 < end) q++; q++; }
            v = s; vl = (size_t)(q - s); isStr = true;
            return true;
        }
        const char* s = q;
        while (q < end && *q != ',' && *q != '}' && *q != ']') q++;
        v = s; vl = (size_t)(q - s); isStr = false;
        return true;
    }
    return false;
}

bool num(const char* o, size_t n, const char* key, double& out) {
    const char* v; size_t vl; bool s;
    if (!val(o, n, key, v, vl, s) || s || !vl) return false;
    if (vl >= 4 && !strncmp(v, "null", 4)) return false;
    char buf[24];
    const size_t k = vl < sizeof buf - 1 ? vl : sizeof buf - 1;
    memcpy(buf, v, k); buf[k] = 0;
    char* e;
    out = strtod(buf, &e);
    return e != buf;
}

bool str(const char* o, size_t n, const char* key, char* out, size_t cap) {
    const char* v; size_t vl; bool s;
    if (!val(o, n, key, v, vl, s) || !s) return false;
    copyTrim(out, cap, v, vl);
    return true;
}

}  // namespace

bool readFeedObject(const char* o, size_t n, uint32_t nowMs) {
    char hex[8] = "";
    if (!str(o, n, "hex", hex, sizeof hex)) return false;
    const char* h = hex[0] == '~' ? hex + 1 : hex;   // "~" marks a non-ICAO (TIS-B) address
    uint32_t icao = 0;
    int digits = 0;
    for (; *h; h++) { const int v = hexVal(*h); if (v < 0) return false; icao = icao << 4 | (uint32_t)v; digits++; }
    if (digits != 6) return false;
    Aircraft* a = upsert(icao, nowMs);
    a->src |= 1;
    str(o, n, "flight", a->call, sizeof a->call);
    str(o, n, "t", a->type, sizeof a->type);
    str(o, n, "category", a->cat, sizeof a->cat);
    double d;
    {
        // alt_baro is a number, or the string "ground".
        const char* v; size_t vl; bool s;
        if (val(o, n, "alt_baro", v, vl, s)) {
            if (s) { a->ground = (vl == 6 && !strncmp(v, "ground", 6)); }
            else if (num(o, n, "alt_baro", d)) { a->altFt = (int32_t)lround(d); a->ground = false; }
        }
    }
    if (num(o, n, "gs", d))        a->gsKt = (uint16_t)lround(d);
    if (num(o, n, "track", d))     a->track = (int16_t)(lround(d) % 360);
    if (num(o, n, "baro_rate", d)) a->vrFpm = (int32_t)lround(d);
    if (num(o, n, "dbFlags", d))   a->dbFlags = (uint8_t)d;
    {
        char sq[6] = "";
        if (str(o, n, "squawk", sq, sizeof sq)) a->squawk = (uint16_t)atoi(sq);
        char em[12] = "";
        if (str(o, n, "emergency", em, sizeof em) && em[0] && strcmp(em, "NONE") != 0 && a->squawk == 0)
            a->squawk = 7700;
    }
    double lat, lon;
    if (num(o, n, "lat", lat) && num(o, n, "lon", lon)) setPosition(*a, lat, lon);
    else classify(*a);
    return true;
}

void FeedParser::begin(uint32_t nowMs) {
    m_now = nowMs; m_count = 0; m_depth = 0; m_inStr = m_esc = false;
    m_inAc = false; m_acDepth = 0; m_key[0] = 0; m_keyLen = 0; m_keyCollect = false;
    m_collect = false; m_overflow = false; m_len = 0;
}

void FeedParser::objectDone() {
    if (!m_overflow && m_len) {
        m_obj[m_len] = 0;
        if (readFeedObject(m_obj, m_len, m_now)) m_count++;
    }
    m_collect = false; m_overflow = false; m_len = 0;
}

void FeedParser::feed(const char* p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const char c = p[i];
        if (m_collect) {
            if (m_len < OBJ_MAX) m_obj[m_len++] = c; else m_overflow = true;
        }
        if (m_inStr) {
            if (m_esc) { m_esc = false; continue; }
            if (c == '\\') { m_esc = true; continue; }
            if (c == '"') {
                m_inStr = false;
                if (m_keyCollect) { m_key[m_keyLen] = 0; m_keyCollect = false; }
                continue;
            }
            if (m_keyCollect) {
                if (m_keyLen < sizeof m_key - 1) m_key[m_keyLen++] = c;
                else m_keyCollect = false, m_key[0] = 0;
            }
            continue;
        }
        switch (c) {
            case '"':
                m_inStr = true;
                // A string at depth 1 (the top object's own keys): remember it,
                // so the "[" after "ac": is known for what it is.
                if (m_depth == 1 && !m_inAc) { m_keyCollect = true; m_keyLen = 0; }
                break;
            case '{':
                m_depth++;
                if (m_inAc && m_depth == m_acDepth + 1 && !m_collect) {
                    m_collect = true; m_overflow = false; m_len = 0;
                    m_obj[m_len++] = '{';
                }
                break;
            case '}':
                if (m_collect && m_depth == m_acDepth + 1) objectDone();
                m_depth--;
                break;
            case '[':
                m_depth++;
                if (m_depth == 2 && !m_inAc && (!strcmp(m_key, "ac") || !strcmp(m_key, "aircraft"))) { m_inAc = true; m_acDepth = m_depth; }
                break;
            case ']':
                if (m_inAc && m_depth == m_acDepth) m_inAc = false;
                m_depth--;
                break;
            default: break;
        }
    }
}

}  // namespace Sky

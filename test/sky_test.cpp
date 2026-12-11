// NinjaWatch — SKY: the Mode S decoder against the reference frames in
// Junzi Sun's "The 1090 MHz Riddle" (mode-s.org), the SBS-1 and feed parsers
// against canned lines, and the table's alerts.
#include "sky.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int s_fail = 0;
static void ck(const char* what, bool ok) {
    printf("  %-56s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) s_fail++;
}
static void suite(const char* name) { printf("\n%s\n", name); }
static bool near(double a, double b, double tol) { return fabs(a - b) <= tol; }

int main() {
    suite("CRC");
    {
        const uint8_t good[14] = {0x8D,0x48,0x40,0xD6,0x20,0x2C,0xC3,0x71,0xC3,0x2C,0xE0,0x57,0x60,0x98};
        ck("an intact frame leaves no remainder", Sky::crc24(good, 14) == 0);
        uint8_t bad[14]; memcpy(bad, good, 14); bad[6] ^= 0x10;
        ck("one flipped bit does", Sky::crc24(bad, 14) != 0);
    }

    suite("Identification");
    {
        Sky::clear();
        ck("frame accepted", Sky::rxLine("*8D4840D6202CC371C32CE0576098;", 1000));
        const Sky::Aircraft* a = Sky::find(0x4840D6);
        ck("aircraft 4840D6", a != nullptr);
        ck("callsign KLM1023", a && !strcmp(a->call, "KLM1023"));
    }

    suite("Airborne position, global decode");
    {
        Sky::clear();
        Sky::clearHome();
        // Odd first, then even: the even one is newest.
        ck("odd frame", Sky::rxLine("*8D40621D58C386435CC412692AD6;", 1000));
        ck("even frame", Sky::rxLine("*8D40621D58C382D690C8AC2863A7;", 3000));
        const Sky::Aircraft* a = Sky::find(0x40621D);
        ck("has a position", a && a->hasPos);
        ck("latitude 52.2572", a && near(a->lat7 / 1e7, 52.2572, 0.0005));
        ck("longitude 3.9194", a && near(a->lon7 / 1e7, 3.91937, 0.0005));
        ck("altitude 38000 ft", a && a->altFt == 38000);
        ck("one dot on its trail", a && a->trailN == 1);
    }

    suite("Airborne position, local decode near home");
    {
        Sky::clear();
        Sky::setHome(52.258, 3.918);
        ck("one even frame", Sky::rxLine("*8D40621D58C382D690C8AC2863A7;", 1000));
        const Sky::Aircraft* a = Sky::find(0x40621D);
        ck("placed from one message", a && a->hasPos);
        ck("latitude 52.2572", a && near(a->lat7 / 1e7, 52.2572, 0.0005));
        ck("longitude 3.9194", a && near(a->lon7 / 1e7, 3.91937, 0.0005));
        ck("distance under 1 nm", a && a->distNm < 1.0f);
    }

    suite("Airborne velocity");
    {
        Sky::clear();
        ck("frame accepted", Sky::rxLine("*8D485020994409940838175B284F;", 1000));
        const Sky::Aircraft* a = Sky::find(0x485020);
        ck("159 kt", a && a->gsKt == 159);
        ck("track 183", a && a->track == 183);
        ck("descending 832 fpm", a && a->vrFpm == -832);
    }

    suite("Receiver framing");
    {
        Sky::clear();
        ck("AVR with a timestamp", Sky::rxLine("@0123456789AB8D4840D6202CC371C32CE0576098;", 1));
        ck("a damaged frame is refused", !Sky::rxLine("*8D4840D6202CC371C32CE0576099;", 1));
        ck("a short frame is not ADS-B", !Sky::rxLine("*5D4840D6ABCDEF;", 1));
        ck("noise is ignored", !Sky::rxLine("hello", 1));
    }

    suite("SBS-1");
    {
        Sky::clear();
        Sky::setHome(40.0, -75.0);
        ck("MSG,1 callsign", Sky::rxLine("MSG,1,1,1,AE1234,1,2026/12/10,22:00:00.000,2026/12/10,22:00:00.000,PAT21,,,,,,,,,,,0", 1));
        ck("MSG,3 position", Sky::rxLine("MSG,3,1,1,AE1234,1,2026/12/10,22:00:01.000,2026/12/10,22:00:01.000,,1800,,,40.01,-75.01,,,0,0,0,0", 2));
        const Sky::Aircraft* a = Sky::find(0xAE1234);
        ck("callsign PAT21", a && !strcmp(a->call, "PAT21"));
        ck("1800 ft", a && a->altFt == 1800);
        ck("placed", a && a->hasPos && near(a->lat7 / 1e7, 40.01, 1e-5));
        ck("military by its address", a && (a->flags & Sky::F_MIL));
        ck("low and close", a && (a->flags & Sky::F_LOW));
        char h[16], s[48];
        ck("an alert", Sky::takeAlert(h, sizeof h, s, sizeof s));
        ck("headed MILITARY", !strcmp(h, "MILITARY"));
        ck("names it", strstr(s, "PAT21") != nullptr);
        ck("not twice", !Sky::takeAlert(h, sizeof h, s, sizeof s));
    }

    suite("The WiFi feed");
    {
        Sky::clear();
        Sky::setHome(40.0, -75.0);
        char path[64];
        ck("query path", Sky::feedPath(path, sizeof path, 25) && !strcmp(path, "/v2/point/40.0000/-75.0000/25"));
        const char* body =
            "{\"ac\":[{\"hex\":\"a1b2c3\",\"type\":\"adsb_icao\",\"flight\":\"N911PD  \",\"r\":\"N911PD\","
            "\"t\":\"EC35\",\"dbFlags\":2,\"alt_baro\":1200,\"gs\":95.4,\"track\":271.2,\"category\":\"A7\","
            "\"squawk\":\"1200\",\"lat\":40.012,\"lon\":-75.004,\"mlat\":[],\"tisb\":[],\"seen\":0.3},"
            "{\"hex\":\"~1f00aa\",\"flight\":\"UAL12   \",\"alt_baro\":\"ground\",\"lat\":40.2,\"lon\":-75.3},"
            "{\"hex\":\"abcdef\",\"flight\":\"DAL4 \\\"Q\\\"\",\"alt_baro\":35000,\"lat\":40.5,\"lon\":-74.5,"
            "\"nav_modes\":[\"autopilot\",\"vnav\"],\"lastPosition\":{\"lat\":1,\"lon\":2}}],"
            "\"msg\":\"No error\",\"now\":1765411200000,\"total\":3}";
        Sky::FeedParser fp;
        fp.begin(5000);
        // In small pieces, the way a socket hands it over.
        for (size_t i = 0, n = strlen(body); i < n; i += 7) fp.feed(body + i, n - i < 7 ? n - i : 7);
        ck("three aircraft read", fp.aircraft() == 3);
        const Sky::Aircraft* h = Sky::find(0xA1B2C3);
        ck("callsign N911PD", h && !strcmp(h->call, "N911PD"));
        ck("type EC35", h && !strcmp(h->type, "EC35"));
        ck("a helicopter", h && (h->flags & Sky::F_HELI));
        ck("special", h && (h->flags & Sky::F_GOV));
        ck("low", h && (h->flags & Sky::F_LOW));
        ck("95 kt, track 271", h && h->gsKt == 95 && h->track == 271);
        const Sky::Aircraft* g = Sky::find(0x1F00AA);
        ck("TIS-B address read", g != nullptr);
        ck("on the ground", g && g->ground);
        const Sky::Aircraft* d = Sky::find(0xABCDEF);
        ck("escaped quote survives", d && d->altFt == 35000);
        ck("its own position, not lastPosition", d && near(d->lat7 / 1e7, 40.5, 1e-6));
        Sky::sort();
        ck("nearest first", Sky::count() == 3 && Sky::at(0).icao == 0xA1B2C3);
    }

    suite("Trails and the table");
    {
        Sky::clear();
        Sky::setHome(40.0, -75.0);
        Sky::Aircraft* a = Sky::upsert(0x123456, 1);
        for (int i = 0; i < 30; i++) Sky::setPosition(*a, 40.0 + i * 0.01, -75.0);
        ck("trail capped", a->trailN == Sky::TRAIL_N);
        ck("newest dot last", a->trail[Sky::TRAIL_N - 1].lat7 == a->lat7);
        Sky::setPosition(*a, a->lat7 / 1e7 + 0.0001, -75.0);
        ck("a tiny move adds no dot", a->trail[Sky::TRAIL_N - 1].lat7 != a->lat7);
        for (uint32_t k = 0; k < 40; k++) Sky::upsert(0x200000 + k, 10 + k);
        ck("never more than MAX", Sky::count() == Sky::MAX);
        Sky::expire(100, 60);
        ck("stale ones expire", Sky::count() < Sky::MAX);
        ck("compass", !strcmp(Sky::compass8(350), "N") && !strcmp(Sky::compass8(100), "E"));
    }

    printf("\n%s\n", s_fail ? "sky: FAILURES" : "sky: all ok");
    return s_fail ? 1 : 0;
}

// NinjaWatch — SKY: the aircraft overhead.
//
// The ESP32's radio hears 2.4 GHz only; aircraft announce themselves on
// 1090 MHz (ADS-B). So the planes come from one of two places, or both:
//
//   WIFI      a live feed of the aircraft near this board's location, fetched
//             over WiFi from an ADS-B aggregator (ADSB.lol by default). Its
//             answer is the ADSBExchange v2 JSON shape, read by FeedParser.
//   RECEIVER  a 1090 MHz ADS-B receiver module wired to the board's serial
//             port, sending either raw AVR frames ("*8D...;") or SBS-1
//             BaseStation lines ("MSG,3,...") -- both are read by rxLine().
//
// Everything in this file and in sky.cpp is plain C++ over buffers: no radio,
// no socket, no clock of its own. The host test (test/sky_test.cpp) drives the
// Mode S decoder with the reference frames from "The 1090 MHz Riddle", the
// feed parser with a canned answer, and the table with made-up traffic. The
// parts that touch WiFi and the UART are in sky_link.cpp.
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace Sky {

// Where the planes come from. Saved in Settings; OFF costs nothing at all.
enum class Source : uint8_t { OFF = 0, WIFI = 1, RECEIVER = 2, BOTH = 3 };
const char* sourceName(Source s);
inline bool usesWifi(Source s)     { return s == Source::WIFI || s == Source::BOTH; }
inline bool usesReceiver(Source s) { return s == Source::RECEIVER || s == Source::BOTH; }

// What makes an aircraft worth a second look. A bit set, so one aircraft can
// be several things at once (a military helicopter flying low).
enum Flag : uint8_t {
    F_MIL   = 0x01,   // military: the feed's database says so, or a US
                      // military ICAO address (AE0000-AFFFFF) off the receiver
    F_HELI  = 0x02,   // a rotorcraft (emitter category A7)
    F_EMERG = 0x04,   // squawking 7500, 7600 or 7700, or declaring an emergency
    F_LOW   = 0x08,   // under LOW_FT and within LOW_NM of home
    F_GOV   = 0x10,   // the feed marks it "interesting": government, police,
                      // and other special-use aircraft
};
constexpr int32_t LOW_FT = 2500;
constexpr float   LOW_NM = 3.0f;

constexpr uint8_t MAX     = 24;   // aircraft held at once; the nearest win
constexpr uint8_t TRAIL_N = 10;   // positions kept per aircraft: its flight path

struct Fix { int32_t lat7, lon7; };   // degrees x 10^7

struct Aircraft {
    uint32_t icao      = 0;          // 24-bit address; 0 = an empty slot
    char     call[9]   = "";         // callsign, trailing spaces removed
    char     type[5]   = "";         // ICAO type code from the feed ("B738"), or ""
    char     cat[3]    = "";         // emitter category ("A3", "A7"), or ""
    bool     hasPos    = false;
    int32_t  lat7 = 0, lon7 = 0;     // newest position
    int32_t  altFt     = INT32_MIN_ALT; // barometric altitude; INT32_MIN_ALT = unknown
    int32_t  vrFpm     = 0;          // vertical rate
    bool     ground    = false;
    uint16_t gsKt      = 0;          // ground speed
    int16_t  track     = -1;         // degrees true, -1 = unknown
    uint16_t squawk    = 0;          // as written (7700 is 7700), 0 = unknown
    uint8_t  flags     = 0;          // Flag bits
    uint8_t  dbFlags   = 0;          // the feed's own flags, kept for classify()
    uint8_t  src       = 0;          // 1 = WIFI, 2 = RECEIVER, 3 = both
    uint32_t seenMs    = 0;          // millis() of the newest message
    // Flight path: the last TRAIL_N positions, oldest first.
    Fix      trail[TRAIL_N];
    uint8_t  trailN    = 0;
    // Derived from home, by derive(): only meaningful with hasPos and a home.
    float    distNm    = 0.0f;
    float    bearing   = 0.0f;
    // CPR halves from the receiver, waiting for their partner.
    uint32_t cprLat[2] = {0, 0}, cprLon[2] = {0, 0};
    uint32_t cprMs[2]  = {0, 0};
    static constexpr int32_t INT32_MIN_ALT = -100000;
};

// ---- the table ---------------------------------------------------------------
void     clear();
uint8_t  count();
const Aircraft& at(uint8_t i);         // 0..count()-1, nearest first after sort()
Aircraft* find(uint32_t icao);
Aircraft* upsert(uint32_t icao, uint32_t nowMs);   // finds or makes room; never null
void     expire(uint32_t nowMs, uint32_t maxAgeMs = 60000);
void     sort();                        // nearest first, the ones without a position last
// A new position: kept as the aircraft's own, and on its trail when it moved
// far enough from the last point to be worth a dot (about 0.15 nm).
void     setPosition(Aircraft& a, double lat, double lon);
void     classify(Aircraft& a);
void     derive(Aircraft& a);

// ---- home: where "overhead" is ------------------------------------------------
// From the GPS when there is a fix, else the location set on the flasher page
// or the console (SKY HOME lat lon). Without one the radar has no centre: the
// WiFi feed cannot ask, and the receiver's aircraft are listed but not placed.
void setHome(double lat, double lon);
void clearHome();
bool home(double& lat, double& lon);

// ---- alerts: aircraft that became notable since the last call ----------------
// One at a time: fills head ("MILITARY", "HELICOPTER", "EMERGENCY", "LOW PASS",
// "SPECIAL") and sub ("RCH123  2400 FT  1.8 NM N") and returns true. An
// aircraft is announced once per flag it gains, not on every refresh.
bool takeAlert(char* head, size_t headCap, char* sub, size_t subCap);
// How many aircraft in the table carry any Flag.
uint8_t notableCount();

// ---- the WiFi feed -----------------------------------------------------------
// The query for the aircraft within radiusNm of home, as a path on the feed's
// host: "/v2/point/52.2572/3.9194/25". False without a home.
bool feedPath(char* out, size_t cap, uint16_t radiusNm);

// Reads an ADSBExchange-v2 answer in pieces as it arrives off the socket, so
// the whole body never has to fit in RAM: each aircraft object is cut out of
// the "ac" array and read on its own (objects longer than OBJ_MAX are skipped).
class FeedParser {
public:
    static constexpr size_t OBJ_MAX = 1400;
    void     begin(uint32_t nowMs);
    void     feed(const char* p, size_t n);
    uint16_t aircraft() const { return m_count; }   // objects read this answer
private:
    uint32_t m_now = 0;
    uint16_t m_count = 0;
    int      m_depth = 0;          // brace/bracket depth in the whole document
    bool     m_inStr = false, m_esc = false;
    bool     m_inAc = false;       // inside the "ac" array
    int      m_acDepth = 0;
    char     m_key[12] = "";       // the last key seen at depth 1
    uint8_t  m_keyLen = 0;
    bool     m_keyCollect = false;
    bool     m_collect = false;    // copying an aircraft object
    bool     m_overflow = false;
    size_t   m_len = 0;
    char     m_obj[OBJ_MAX + 1];
    void objectDone();
};
// One aircraft object (the braces included), as FeedParser cuts them out.
bool readFeedObject(const char* obj, size_t len, uint32_t nowMs);

// ---- the receiver ------------------------------------------------------------
// One line off the receiver's UART: "*<hex>;" or "@<12 hex timestamp><hex>;"
// (AVR raw), or an SBS-1 "MSG,..." line. True when it updated an aircraft.
bool rxLine(const char* line, uint32_t nowMs);
// One Mode S frame, 7 or 14 bytes. Only DF17/DF18 extended squitters with a
// good CRC are read: identification, airborne position and airborne velocity.
bool modeS(const uint8_t* msg, uint8_t len, uint32_t nowMs);
// The Mode S CRC-24 over the whole frame: 0 for a frame that is intact.
uint32_t crc24(const uint8_t* msg, uint8_t len);
uint32_t rxGood();   // frames/lines that updated something
uint32_t rxBad();    // frames that failed their CRC or would not parse

// ---- CPR, exposed for the test -----------------------------------------------
int  cprNL(double lat);
bool cprGlobal(uint32_t latE, uint32_t lonE, uint32_t latO, uint32_t lonO,
               bool oddNewest, double& lat, double& lon);
bool cprLocal(uint32_t latCpr, uint32_t lonCpr, bool odd,
              double refLat, double refLon, double& lat, double& lon);

// ---- geometry ------------------------------------------------------------------
float distanceNm(double lat1, double lon1, double lat2, double lon2);
float bearingDeg(double lat1, double lon1, double lat2, double lon2);
const char* compass8(float deg);   // "N", "NE", ...

}

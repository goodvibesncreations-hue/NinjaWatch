// NinjaWatch — SKY's link to the world: the WiFi feed, the receiver's UART,
// the saved settings, and the console. The table and the decoders are in sky.h.
//
// WIFI FEED. Fetched only while the SKY RADAR screen is open: the detector
// hands the radio over the way HUMAN SENSING and a WiFi update do
// (DetectionEngine::startUpdateRadio), the board joins the saved network, and
// asks the feed for the aircraft within the radar's range every REFRESH_MS.
// Leaving the screen gives the radio back to the detector.
//
// The default feed is ADSB.lol (openly licensed, ODbL: credit it): over HTTPS
// on the boards with room for a TLS client, over plain HTTP on the classic
// ESP32 (the 4 MB CYDs), whose app slots have no room for one. A feed that
// only answers HTTPS shows FEED WANTS HTTPS there. "SKY FEED
// http://host[:port][/path]" on the console points the board at another
// plain-HTTP feed: a local readsb/dump1090 (".../data/aircraft.json") or a
// proxy in front of an aggregator.
//
// RECEIVER. A 1090 MHz ADS-B module's serial output (AVR raw or SBS-1) on the
// CYD's P3 connector, GPIO35 (CN1's GPIO27 on a cyd-gps build, whose GPS has
// P3). Read all the time when RECEIVER or BOTH is chosen, alongside detection,
// at 115200 baud unless the console says otherwise (SKY BAUD n); with nothing
// heard it tries 921600, 230400 and 57600 in turn.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include "sky.h"

namespace SkyLink {

constexpr uint32_t REFRESH_MS = 30000;   // ADSB.lol: 500 requests a day without a key

void begin();                    // load settings; start the receiver if chosen
void tick(uint32_t nowMs);       // every loop: receiver, home, feed, expiry

// The SKY RADAR screen.
void openScreen();               // the caller has already paused the detector if wantsWifi()
void closeScreen();              // ...and resumes it after this
bool screenOpen();
bool wantsWifi();                // the source includes the WiFi feed (and the board can fetch)

Sky::Source source();
void        cycleSource();       // OFF -> WIFI -> RECEIVER -> BOTH (RECEIVER only where wired)
bool        receiverBuilt();     // this board has a receiver port
uint16_t    rangeNm();
void        cycleRange();        // 10, 25, 50, 100

// One line for the screen: what the feed and the receiver are doing.
void statusLine(char* out, size_t cap, uint32_t nowMs);
bool hasHome();

// The table is written by the feed's task and read by the screen: hold the
// lock around reading it.
void lock();
void unlock();

// A notable aircraft for the main screen: true once per aircraft and reason,
// at most one a minute.
bool takeAlert(char* head, size_t headCap, char* sub, size_t subCap, uint32_t nowMs);

// "SKY ..." on the console. True when the line was one of ours.
//   SKY                 status
//   SKY HOME lat lon    set the home location (the flasher page sends this)
//   SKY HOME OFF        forget it
//   SKY SOURCE OFF|WIFI|RX|BOTH
//   SKY RANGE nm
//   SKY FEED url        the feed: https://api.adsb.lol (default) or http://...
//   SKY BAUD n          the receiver's speed (0: search)
//   SKY DEMO            made-up traffic around home, for a look at the screen
//   SKY OPEN            open the SKY RADAR screen
bool console(const char* line);
// SKY OPEN asked for the screen: true once.
bool takeOpenRequest();

// Made-up traffic around home (the emulator, and SKY DEMO).
void demo(uint32_t nowMs);

}

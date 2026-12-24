// Wi-Fi PCAP capture. NinjaWatch already runs the radio in promiscuous mode
// for its detectors (src/detection.cpp, onWifiFrame). This taps that same
// stream and keeps the raw 802.11 frames in a PCAP buffer you can open in
// Wireshark.
//
// It only ever records what the sniffer already hears -- it transmits nothing.
// The frames land on whatever channel the detector is on at the time (it hops
// while scanning), so a capture is a sweep across channels, not one locked
// channel, unless HUMAN SENSING or another feature has pinned the channel.
//
// There is no SD card on the watch, so a capture lives in PSRAM and comes off
// over USB: start it, let it fill, then DUMP it to a PC with
// tools/wifi_pcap_pull.py. On a board with an SD card the same buffer can be
// written straight to a .pcap file.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace Pcap {
// Allocate the capture buffer once (PSRAM where there is any). Safe to call
// more than once. False if there was no room, in which case capture is off
// for this boot.
bool begin();
bool available();         // begin() found room

bool toggle();            // start or stop; returns the new on-state
bool capturing();
void clear();             // throw the buffer away and start it empty (stops capture)

// Called from the sniffer for every frame. Cheap and does nothing unless a
// capture is running. len is the real on-air length; up to the snap length is
// kept.
void feed(const uint8_t* frame, uint16_t len, int8_t rssi, uint8_t channel);

uint32_t frames();        // frames kept this capture
uint32_t bytes();         // PCAP bytes held (headers + frames)
uint32_t capacity();      // buffer size
bool full();              // the buffer filled and capture stopped itself

// Stream the whole .pcap over USB, between "=== PCAP BEGIN ===" and
// "=== PCAP END ===" markers, through the given writer (as WIGLE export does).
// Stops the capture first so the file is consistent. Returns bytes streamed.
typedef bool (*Writer)(const char* data, size_t n);
size_t dumpUsb(Writer write);
}

// NinjaWatch — Reticulum Network Stack (microReticulum) integration.
//
// Staged build:
//   1 (done)  — prove the stack compiles/links/fits on watch206.
//   2 (here)  — a real node over WiFi: persistent identity (NVS), a UDP
//               interface, a destination, and periodic announces.
//   3         — bridge RNS to the LoRa radio on boards that have one.
//   4         — LXMF messaging + UI.
//
// Everything is compiled only when SQW_RETICULUM is defined (watch206 today);
// src/reticulum/ is excluded from every other board in platformio.ini.
#pragma once
#include <cstdint>
#if defined(SQW_RETICULUM)
namespace Ret {

// Call once from setup(). Bring-up itself is lazy and happens in loop() once
// WiFi is available, so this is safe to call before the network is up.
void begin();

// Call every main loop. Drives the RNS stack, starts it when WiFi first comes
// up, and re-announces the node periodically. Cheap and safe to call always.
void loop();

// True once the node is up and announcing.
bool running();

// The node's Reticulum destination address (hash) as a hex string, or "" until
// the node has started. For the Diagnostics screen.
const char* address();

// True while the WiFi (UDP) transport is live.
bool wifiUp();

// Other NinjaWatch nodes discovered via their announces.
int         peerCount();
const char* peerName(int i);   // "" if i is out of range
const char* peerHash(int i);

// Last text message received from a peer, and how many have arrived.
const char* lastMessage();
uint32_t    messageCount();

// Send a short text to a discovered peer (NinjaWatch-to-NinjaWatch, not LXMF).
// Returns false if the node isn't up or the peer index is invalid.
bool sendText(int peerIndex, const char* text);

#if defined(SQUACH_LORA)
// Turn the LoRa interface on or off. Off by default, because the radio is shared
// with the multi-protocol sniffer; enabling it claims the radio for Reticulum.
// A future menu/NVS setting drives this.
void loraEnable(bool on);
bool loraRunning();
#endif

}  // namespace Ret
#endif

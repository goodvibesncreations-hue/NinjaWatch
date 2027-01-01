// NinjaWatch — Reticulum Network Stack (microReticulum) integration.
// See include/reticulum.h for the staged plan. Compiled only for watch206
// (SQW_RETICULUM); src/reticulum/ is excluded from every other board in
// platformio.ini.
//
// Stage 2: a real node over WiFi. It brings up the RNS stack with a persistent
// identity (stored in NVS so the watch keeps its Reticulum address across OTA
// updates, exactly like the critters survive updates), registers a UDP
// interface on the local network, creates a NinjaWatch destination, and
// announces it so other Reticulum nodes can see and reach the watch.
//
// microReticulum uses C++ exceptions; the whole setup is wrapped so a failure
// there can never take the watch down. The LoRa interface (stage 3) and LXMF
// messaging (stage 4) attach to this same stack later.
#if defined(SQW_RETICULUM)

#include "reticulum.h"

#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>

// A no-op filesystem satisfies RNS's filesystem requirement (it throws if none
// is registered) without mounting anything — so we never touch the shared
// Marauder spiffs partition. RNS path/destination tables then live in RAM and
// are re-learned from announces after a reboot; the one thing that must persist,
// the identity, we store in NVS ourselves below.
#define USTORE_USE_NOOPFS
#include <microStore/Adapters/NoopFileSystem.h>

#include "UDPInterface.h"
#include <microReticulum.h>

#if defined(SQUACH_LORA)
#include "lora_rns.h"
#endif

namespace Ret {

namespace {

// RNS objects are reference types; construct them empty (NONE) and assign real
// instances during setup, the pattern microReticulum's own examples use.
RNS::Reticulum  s_reticulum({RNS::Type::NONE});
RNS::Interface  s_udp({RNS::Type::NONE});
RNS::Identity   s_identity({RNS::Type::NONE});
RNS::Destination s_destination({RNS::Type::NONE});

bool     s_started     = false;
uint32_t s_lastAnnounce = 0;
char     s_addr[33]    = "";   // destination hash as hex, for the UI/diagnostics

#if defined(SQUACH_LORA)
// LoRa transport. Off by default: the radio is shared with the multi-protocol
// sniffer, so Reticulum-LoRa only claims it when the user turns it on (a future
// menu/NVS toggle). When enabled it is registered alongside the UDP interface
// and serviced by the same RNS loop.
RNS::Interface s_lora({RNS::Type::NONE});
bool           s_loraEnabled = false;
bool           s_loraUp      = false;
#endif

// How often to re-announce our destination so the network keeps a path to us.
const uint32_t ANNOUNCE_INTERVAL_MS = 120000;  // 2 minutes

// Our place in the Reticulum namespace. Other nodes address the watch by the
// destination hash this produces (shown on the Diagnostics screen).
const char* APP_NAME = "ninjawatch";
const char* ASPECT   = "node";

// --- Peer discovery + messaging ---------------------------------------------
// Other NinjaWatch Reticulum nodes we have heard announce, found via an announce
// handler filtered to our own aspect. This is NinjaWatch-to-NinjaWatch, not LXMF
// (no C++ LXMF exists yet); Sideband/NomadNet interop would be a later port.
struct Peer {
    RNS::Identity identity{RNS::Type::NONE};
    char     hash[33] = "";
    char     name[24] = "";
    uint32_t lastSeen = 0;
    bool     used     = false;
};
const int MAX_PEERS = 8;
Peer      s_peers[MAX_PEERS];
int       s_peerCount = 0;

// Last received text message (for the UI/diagnostics).
char      s_lastMsg[64]     = "";
uint32_t  s_msgCount        = 0;

void notePeer(const RNS::Bytes& hash, const RNS::Identity& id, const RNS::Bytes& app_data) {
    String hhex = hash.toHex().c_str();
    if (hhex == s_addr) return;                      // ignore our own announce
    for (int i = 0; i < MAX_PEERS; i++)              // already known? refresh it
        if (s_peers[i].used && hhex == s_peers[i].hash) { s_peers[i].lastSeen = millis(); return; }

    int slot = -1; uint32_t oldest = 0xFFFFFFFFu;    // free slot, else the stalest
    for (int i = 0; i < MAX_PEERS; i++) {
        if (!s_peers[i].used) { slot = i; break; }
        if (s_peers[i].lastSeen < oldest) { oldest = s_peers[i].lastSeen; slot = i; }
    }
    if (slot < 0) return;
    if (!s_peers[slot].used) { s_peers[slot].used = true; s_peerCount++; }
    s_peers[slot].identity = id;
    strncpy(s_peers[slot].hash, hhex.c_str(), 32); s_peers[slot].hash[32] = 0;
    String nm = app_data.toString().c_str();
    strncpy(s_peers[slot].name, nm.c_str(), sizeof(s_peers[slot].name) - 1);
    s_peers[slot].name[sizeof(s_peers[slot].name) - 1] = 0;
    s_peers[slot].lastSeen = millis();
    Serial.printf("[reticulum] peer: %s (%s)\n", s_peers[slot].name, s_peers[slot].hash);
}

// Records NinjaWatch peers as they announce (filtered to our aspect).
class NodeAnnounceHandler : public RNS::AnnounceHandler {
public:
    NodeAnnounceHandler() : RNS::AnnounceHandler("ninjawatch.node") {}
    virtual void received_announce(const RNS::Bytes& destination_hash,
                                   const RNS::Identity& announced_identity,
                                   const RNS::Bytes& app_data) override {
        try { notePeer(destination_hash, announced_identity, app_data); }
        catch (const std::exception& e) { Serial.printf("[reticulum] announce: %s\n", e.what()); }
    }
};
RNS::HAnnounceHandler s_announceHandler{nullptr};

// Load the node's identity from NVS, or create one and save it. Storing the
// 64-byte private key (X25519 + Ed25519) in NVS keeps the watch's Reticulum
// address stable across firmware updates, since NVS is never rewritten by an
// app-slot OTA.
RNS::Identity loadOrCreateIdentity() {
    Preferences p;
    RNS::Identity id({RNS::Type::NONE});
    if (p.begin("reticulum", false)) {
        String hex = p.getString("idkey", "");
        if (hex.length() == 128) {
            id = RNS::Identity(false);            // no auto-generated keys
            RNS::Bytes prv;
            prv.assignHex(hex.c_str());
            id.load_private_key(prv);
        } else {
            id = RNS::Identity();                 // generate a fresh keypair
            RNS::Bytes prv = id.get_private_key();
            p.putString("idkey", prv.toHex().c_str());
        }
        p.end();
    } else {
        id = RNS::Identity();                     // NVS unavailable: ephemeral
    }
    return id;
}

// A text message addressed to our destination from another NinjaWatch node.
void onPacket(const RNS::Bytes& data, const RNS::Packet& packet) {
    String txt = data.toString().c_str();
    strncpy(s_lastMsg, txt.c_str(), sizeof(s_lastMsg) - 1);
    s_lastMsg[sizeof(s_lastMsg) - 1] = 0;
    s_msgCount++;
    Serial.printf("[reticulum] msg: \"%s\"\n", s_lastMsg);
}

// Whether at least one transport can run right now (WiFi up, or LoRa enabled).
bool anyTransportReady() {
    if (WiFi.status() == WL_CONNECTED) return true;
#if defined(SQUACH_LORA)
    if (s_loraEnabled) return true;
#endif
    return false;
}

void startIfReady() {
    if (s_started) return;
    if (!anyTransportReady()) return;

    try {
        // Filesystem (no-op: keeps RNS happy, stores nothing).
        microStore::Adapters::NoopFileSystem fs;
        fs.init();
        RNS::Utilities::OS::register_filesystem(fs);

        // The stack itself. This node is an endpoint, not a transport relay.
        s_reticulum = RNS::Reticulum();
        s_reticulum.transport_enabled(false);
        s_reticulum.start();

        // UDP interface on the local network (broadcast discovery, port 4242),
        // when WiFi is up.
        if (WiFi.status() == WL_CONNECTED) {
            s_udp = new UDPInterface();
            s_udp.mode(RNS::Type::Interface::MODE_GATEWAY);
            RNS::Transport::register_interface(s_udp);
            s_udp.start();
        }

#if defined(SQUACH_LORA)
        // LoRa interface over the shared radio, only when explicitly enabled.
        if (s_loraEnabled && !s_loraUp) {
            s_lora = new LoRaRNSInterface();
            RNS::Transport::register_interface(s_lora);
            s_lora.start();
            s_loraUp = true;
        }
#endif

        // Persistent identity + our destination.
        s_identity = loadOrCreateIdentity();
        s_destination = RNS::Destination(s_identity, RNS::Type::Destination::IN,
                                         RNS::Type::Destination::SINGLE, APP_NAME, ASPECT);
        s_destination.set_packet_callback(onPacket);
        s_destination.set_proof_strategy(RNS::Type::Destination::PROVE_ALL);

        // Remember our address for the UI.
        strncpy(s_addr, s_destination.hash().toHex().c_str(), sizeof(s_addr) - 1);
        s_addr[sizeof(s_addr) - 1] = 0;

        // Listen for other NinjaWatch nodes announcing, so the node discovers
        // peers as well as advertising itself.
        s_announceHandler = RNS::HAnnounceHandler(new NodeAnnounceHandler());
        RNS::Transport::register_announce_handler(s_announceHandler);

        s_started = true;
        s_lastAnnounce = 0;   // announce promptly on the next loop
        Serial.printf("[reticulum] up as %s\n", s_addr);
    }
    catch (const std::exception& e) {
        Serial.printf("[reticulum] setup failed: %s\n", e.what());
        // Leave s_started false; we'll retry when called again.
    }
}

}  // namespace

void begin() {
    // Bring-up is lazy (see loop): it waits for WiFi, which NinjaWatch brings up
    // on its own schedule. Nothing to do here but note intent.
}

void loop() {
    startIfReady();
    if (!s_started) return;

    // Pause only if no transport is live (WiFi dropped and LoRa is off), rather
    // than spinning in the stack with nowhere to send.
    if (!anyTransportReady()) return;

    try {
        s_reticulum.loop();   // also services registered interfaces (UDP, LoRa)

        const uint32_t now = millis();
        if (s_destination && (s_lastAnnounce == 0 || now - s_lastAnnounce >= ANNOUNCE_INTERVAL_MS)) {
            s_destination.announce(RNS::bytesFromString("NinjaWatch"));
            s_lastAnnounce = now;
        }
    }
    catch (const std::exception& e) {
        Serial.printf("[reticulum] loop error: %s\n", e.what());
    }
}

bool running() { return s_started; }

const char* address() { return s_addr; }

bool wifiUp() { return s_started && WiFi.status() == WL_CONNECTED; }

int peerCount() { return s_peerCount; }

const char* peerName(int i) {
    return (i >= 0 && i < MAX_PEERS && s_peers[i].used) ? s_peers[i].name : "";
}

const char* peerHash(int i) {
    return (i >= 0 && i < MAX_PEERS && s_peers[i].used) ? s_peers[i].hash : "";
}

const char* lastMessage() { return s_lastMsg; }
uint32_t    messageCount() { return s_msgCount; }

bool sendText(int i, const char* text) {
    if (!s_started || i < 0 || i >= MAX_PEERS || !s_peers[i].used) return false;
    try {
        // Address the peer's identity directly and send one packet. Single-packet
        // RNS messages are encrypted to the peer; this is NinjaWatch-to-NinjaWatch,
        // not LXMF.
        RNS::Destination out(s_peers[i].identity, RNS::Type::Destination::OUT,
                             RNS::Type::Destination::SINGLE, APP_NAME, ASPECT);
        RNS::Packet pkt(out, RNS::bytesFromString(text));
        pkt.send();
        return true;
    }
    catch (const std::exception& e) {
        Serial.printf("[reticulum] send: %s\n", e.what());
        return false;
    }
}

#if defined(SQUACH_LORA)
void loraEnable(bool on) {
    s_loraEnabled = on;
    try {
        if (on && s_started && !s_loraUp) {
            // Core already up (e.g. via WiFi): attach the LoRa interface now.
            s_lora = new LoRaRNSInterface();
            RNS::Transport::register_interface(s_lora);
            s_lora.start();
            s_loraUp = true;
        } else if (!on && s_loraUp) {
            // Hand the radio back to the sniffer.
            RNS::Transport::deregister_interface(s_lora);
            s_lora.stop();
            s_lora = RNS::Interface({RNS::Type::NONE});
            s_loraUp = false;
        }
    }
    catch (const std::exception& e) {
        Serial.printf("[reticulum-lora] enable(%d): %s\n", on ? 1 : 0, e.what());
    }
    // If the core is not up yet, turning it on takes effect on the next loop via
    // startIfReady(), which brings the core up even without WiFi.
}
bool loraRunning() { return s_loraUp; }
#endif

}  // namespace Ret

#endif  // SQW_RETICULUM

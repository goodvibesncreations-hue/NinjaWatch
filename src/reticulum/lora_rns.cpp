// NinjaWatch — Reticulum over LoRa. See lora_rns.h.
#if defined(SQW_RETICULUM) && defined(SQUACH_LORA)

#include "lora_rns.h"
#include <Arduino.h>
#include "lora_radio.h"
#include "lora_pkt.h"

namespace Ret {

namespace {

// RNode-style US LoRa channel: 915 MHz, 125 kHz, SF8, CR4/5, CRC on, private
// sync. These are the parameters microReticulum's LoRa example uses; the exact
// region/channel will want tuning against the user's other RNode gear on real
// hardware, which is why Reticulum-LoRa mode is opt-in.
const Lora::Profile RNS_PROFILE = {
    "Reticulum US",          // name
    915000000u,              // freqHz
    1250,                    // bwKhz10  (125.0 kHz, in units of 100 Hz)
    8,                       // sf
    5,                       // cr       (denominator: 4/5)
    0x12,                    // sync     (SX126x private / RNode)
    20,                      // preamble symbols
    Lora::PF_CRC,            // flags    (RNode appends a payload CRC)
    0,                       // implicitLen
    Lora::Proto::RETICULUM,  // hint
    Lora::PG_MESH_US,        // group
};

inline bool    isSplit(uint8_t h) { return (h & LoRaRNSInterface::HEADER_SPLIT) != 0; }
inline uint8_t seqOf(uint8_t h)   { return  h & LoRaRNSInterface::HEADER_SEQ_MASK; }

}  // namespace

LoRaRNSInterface::LoRaRNSInterface(const char* name) : RNS::InterfaceImpl(name) {
    _IN      = true;
    _OUT     = true;
    _bitrate = 1760;    // ~ SF8 / 125 kHz, for RNS air-time accounting
    _HW_MTU  = 2 * LORA_MAX_PAYLOAD;   // a split packet carries up to two frames
}

bool LoRaRNSInterface::start() {
    // Claim the shared radio for the RNS channel and enter continuous receive.
    if (!LoraRadio::apply(RNS_PROFILE)) { _online = false; return false; }
    LoraRadio::startReceive();
    _rx_seq = SEQ_UNSET;
    _rx_buf.clear();
    _online = true;
    return true;
}

void LoRaRNSInterface::stop() {
    LoraRadio::standby();
    _online = false;
}

void LoRaRNSInterface::loop() {
    if (!_online) return;

    Lora::Packet pk;
    // Drain whatever the radio has heard since last time.
    while (LoraRadio::readPacket(pk)) {
        if (pk.len < 1) continue;
        const uint8_t hdr = pk.data[0];
        RNS::Bytes payload(pk.data + 1, pk.len - 1);

        if (isSplit(hdr)) {
            const uint8_t seq = seqOf(hdr);
            if (_rx_seq == SEQ_UNSET || _rx_seq != seq) {
                // First fragment (or a restart): stash it and wait for the rest.
                _rx_seq = seq;
                _rx_buf = payload;
            } else {
                // Second fragment with the matching sequence: complete the packet.
                RNS::Bytes full = _rx_buf;
                full.append(payload);
                _rx_seq = SEQ_UNSET;
                _rx_buf.clear();
                try { handle_incoming(full); }
                catch (const std::exception& e) { Serial.printf("[reticulum-lora] rx: %s\n", e.what()); }
            }
        } else {
            // Whole packet in one frame.
            _rx_seq = SEQ_UNSET;
            try { handle_incoming(payload); }
            catch (const std::exception& e) { Serial.printf("[reticulum-lora] rx: %s\n", e.what()); }
        }
    }
}

bool LoRaRNSInterface::send_outgoing(const RNS::Bytes& data) {
    if (!_online) return false;
    bool ok = true;
    uint8_t tx[256];
    const uint8_t rand_hi = (uint8_t)(millis() & 0xF0);   // random high nibble padding

    try {
        if ((int)data.size() <= LORA_MAX_PAYLOAD) {
            tx[0] = rand_hi;
            memcpy(tx + 1, data.data(), data.size());
            ok = LoraRadio::transmit(tx, (uint8_t)(1 + data.size()), 17);
        } else {
            // Two-frame split with a shared sequence number (RNS MTU fits in two).
            const uint8_t seq = (_tx_seq++) & HEADER_SEQ_MASK;
            const uint8_t sh  = rand_hi | HEADER_SPLIT | seq;

            tx[0] = sh;
            memcpy(tx + 1, data.data(), LORA_MAX_PAYLOAD);
            ok = LoraRadio::transmit(tx, (uint8_t)(1 + LORA_MAX_PAYLOAD), 17);

            const size_t rem = data.size() - LORA_MAX_PAYLOAD;
            tx[0] = sh;
            memcpy(tx + 1, data.data() + LORA_MAX_PAYLOAD, rem);
            ok = LoraRadio::transmit(tx, (uint8_t)(1 + rem), 17) && ok;
        }
        // Back to listening after a send.
        LoraRadio::startReceive();
        handle_outgoing(data);   // RNS post-send housekeeping
    }
    catch (const std::exception& e) {
        Serial.printf("[reticulum-lora] tx: %s\n", e.what());
        ok = false;
    }
    return ok;
}

}  // namespace Ret

#endif  // SQW_RETICULUM && SQUACH_LORA

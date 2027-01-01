// NinjaWatch — Reticulum over LoRa.
//
// An RNS interface that bridges to NinjaWatch's shared SX1262 (LoraRadio),
// using the same split-packet framing microReticulum's own LoRa interface uses,
// so it interoperates with other RNode / microReticulum LoRa nodes. The radio
// is shared with the multi-protocol sniffer, so this interface is only driven
// while Reticulum-LoRa mode is active (off by default — see reticulum.cpp).
//
// Compiled only on boards that have both a Reticulum node and a LoRa radio.
#pragma once
#if defined(SQW_RETICULUM) && defined(SQUACH_LORA)

#include <microReticulum.h>

namespace Ret {

class LoRaRNSInterface : public RNS::InterfaceImpl {
public:
    explicit LoRaRNSInterface(const char* name = "LoRa");
    virtual ~LoRaRNSInterface() {}

    virtual bool start() override;   // claim the radio, apply RNS profile, receive
    virtual void stop() override;    // release the radio to standby
    virtual void loop() override;    // poll RX, reassemble, hand frames to RNS

    // microReticulum-compatible split-packet framing (header byte: bit 3 = split
    // flag, bits 2:0 = sequence; the high nibble is random padding).
    static constexpr uint8_t HEADER_SPLIT    = 0x08;
    static constexpr uint8_t HEADER_SEQ_MASK = 0x07;
    static constexpr uint8_t SEQ_UNSET       = 0xFF;
    static constexpr int     LORA_MAX_PAYLOAD = 254;   // 255 on-air minus 1 header byte

protected:
    virtual bool send_outgoing(const RNS::Bytes& data) override;

private:
    bool      _online   = false;
    uint8_t   _rx_seq   = SEQ_UNSET;   // sequence of a split RX in progress
    uint8_t   _tx_seq   = 0;           // rolling TX split counter
    RNS::Bytes _rx_buf;                // first half of a split, awaiting the second
};

}  // namespace Ret

#endif  // SQW_RETICULUM && SQUACH_LORA

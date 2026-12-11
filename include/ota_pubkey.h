// SquachWatch-CYD — the public half of the firmware signing key.
//
// Over-the-air updates are only installed when their signature verifies
// against this key (see ota_core.h). The private half never lives in this
// repository: it is the OTA_SIGNING_KEY secret the release workflow signs with,
// plus the owner's offline backup.
//
// A public key is safe to publish. What matters is that this one and that
// secret are a PAIR: sign with anything else and every board refuses the image.
//
// NinjaWatch's own key (ECDSA P-256), generated 2026-12-10. Its private half
// was not kept: until a signing key is set up, over-the-air updates are off
// and NinjaWatch updates over USB with the web flasher. It also means no
// SquachWatch update can ever install over NinjaWatch.
//
// (Upstream: the real key, generated 2026-09-12 (ECDSA P-256).) Replacing it is not a
// quick change: every board in the field only trusts THIS key, so a new one
// reaches them only through a USB install -- or through an over-the-air
// update signed with the old key that carries the new one.
//
// It is kept here as the RAW CURVE POINT rather than as the PEM text it came
// from. Handing mbedtls a PEM means handing it the general-purpose key parser,
// which drags in base64, ASN.1 key structures and RSA -- 15 KB of flash, for
// one fixed key on one curve that this firmware has known since it was built.
// The point below is exactly what that parser would have produced.
//
// The PEM it was taken from, for anyone checking it against the private half:
//
//     -----BEGIN PUBLIC KEY-----
//     MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE6JEw+mL0gsV3A0hJFtgG8WzsLRpv
//     5hPnAhnfmeR8Mi/WARQlcRaweZZZ5Bnc2XihTYcGL/iO7L+8kVSfUDNpVw==
//     -----END PUBLIC KEY-----
//
// To regenerate the array after a key change (the last 65 bytes of the DER
// are the point; 0x04 marks it uncompressed, then X and Y, 32 bytes each):
//
//     openssl ec -pubin -in key.pub.pem -outform DER | tail -c 65 | xxd -i
#pragma once

#define OTA_PUBKEY_IS_TEST 0

// Uncompressed P-256 point: 0x04 || X (32) || Y (32).
static const unsigned char OTA_PUBKEY_POINT[65] = {
    0x04, 0xE8, 0x91, 0x30, 0xFA, 0x62, 0xF4, 0x82, 0xC5, 0x77, 0x03, 0x48,
    0x49, 0x16, 0xD8, 0x06, 0xF1, 0x6C, 0xEC, 0x2D, 0x1A, 0x6F, 0xE6, 0x13,
    0xE7, 0x02, 0x19, 0xDF, 0x99, 0xE4, 0x7C, 0x32, 0x2F, 0xD6, 0x01, 0x14,
    0x25, 0x71, 0x16, 0xB0, 0x79, 0x96, 0x59, 0xE4, 0x19, 0xDC, 0xD9, 0x78,
    0xA1, 0x4D, 0x87, 0x06, 0x2F, 0xF8, 0x8E, 0xEC, 0xBF, 0xBC, 0x91, 0x54,
    0x9F, 0x50, 0x33, 0x69, 0x57,
};

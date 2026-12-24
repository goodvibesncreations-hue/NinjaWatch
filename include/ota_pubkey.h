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
// NinjaWatch's own key (ECDSA P-256), generated 2026-12-24 for the watch's
// WiFi updates and every other board's. Its private half went to the owner
// only, for the OTA_SIGNING_KEY secret; it is not in this repository. A board
// takes over-the-air updates once a USB install has given it this key (the
// 2026-12-10 key before it had no private half, so nothing was lost). No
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
//     MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEBEE50K9PRqN7Qt3qjIOzpiyz9B7z
//     Br2lT3FgVIMllD3yjc+xR40JhwxCRIvNl3yLZixBPWYRto6c/wn64YU11w==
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
    0x04, 0x04, 0x41, 0x39, 0xD0, 0xAF, 0x4F, 0x46, 0xA3, 0x7B, 0x42, 0xDD,
    0xEA, 0x8C, 0x83, 0xB3, 0xA6, 0x2C, 0xB3, 0xF4, 0x1E, 0xF3, 0x06, 0xBD,
    0xA5, 0x4F, 0x71, 0x60, 0x54, 0x83, 0x25, 0x94, 0x3D, 0xF2, 0x8D, 0xCF,
    0xB1, 0x47, 0x8D, 0x09, 0x87, 0x0C, 0x42, 0x44, 0x8B, 0xCD, 0x97, 0x7C,
    0x8B, 0x66, 0x2C, 0x41, 0x3D, 0x66, 0x11, 0xB6, 0x8E, 0x9C, 0xFF, 0x09,
    0xFA, 0xE1, 0x85, 0x35, 0xD7,
};

# Reticulum on NinjaWatch

NinjaWatch can run a [Reticulum](https://reticulum.network/) node — a full
cryptographic network stack — over WiFi, and over LoRa on boards that have a
radio. It is built on [microReticulum](https://github.com/attermann/microReticulum),
the C++ port of Reticulum for microcontrollers.

This is experimental and compiled in only where it fits: the `watch206` build
(4 MB app slots) and the 4 MB-slot LoRa boards (`tdeck-plus` and friends). It is
**not** on the small CYD boards — the stack is ~2.4 MB and will not fit their
1.9 MB slots.

## What works

- **Persistent identity.** On first boot the watch generates a Reticulum identity
  and stores its private key in NVS. Because NVS survives OTA updates, the watch
  keeps the **same Reticulum address across firmware updates** — like the critters.
- **WiFi transport.** Once the watch is on WiFi it brings up a UDP interface
  (broadcast discovery, port 4242) and joins any Reticulum network on the LAN.
- **LoRa transport** (radio boards only). A LoRa interface bridges the shared
  SX1262 with RNode-compatible split-packet framing. **Off by default** — the
  radio is shared with the multi-protocol sniffer — and claimed only when
  Reticulum-LoRa mode is turned on. Exact RNode channel/params need tuning
  against your other gear.
- **Announcing + discovery.** The node announces itself every 2 minutes and
  records other NinjaWatch nodes it hears (`ninjawatch.node` aspect).
- **Basic messaging.** A short text can be sent to a discovered peer as a single
  encrypted RNS packet, NinjaWatch-to-NinjaWatch.

## What it is not (yet)

- **No LXMF.** There is no C++ LXMF implementation, so the watch does **not**
  interoperate with Sideband or NomadNet messaging. Porting LXMF is a separate,
  larger effort. The messaging above is direct RNS packets between NinjaWatch
  nodes only.
- **Not a transport relay.** The watch is an endpoint; it does not route for
  other nodes.

## Build notes

microReticulum needs settings the rest of the firmware does not, applied only to
the Reticulum boards (the shared `[ret]` anchor in `platformio.ini`):

- **C++ exceptions** (`-fexceptions`) and **C++17** — microReticulum uses both.
- **RTTI stays off** — enabling it breaks the link on framework FS typeinfo.
- **LTO disabled** for these envs (in `extra_script.py` / `lto_post.py`):
  exceptions + LTO overflow the Xtensa `call8` range in this toolchain's unwind
  code, producing a "dangerous relocation" link error.

A `NoopFileSystem` satisfies RNS's filesystem requirement without touching the
shared `spiffs` partition; RNS path tables live in RAM and are re-learned from
announces after a reboot.

## Where it lives

- `src/reticulum/reticulum.cpp` — node bring-up, identity, peers, messaging.
- `src/reticulum/lora_rns.{h,cpp}` — the LoRa interface (radio boards).
- `src/reticulum/UDPInterface.{h,cpp}` — vendored from microReticulum.
- `include/reticulum.h` — the `Ret::` API used by `main.cpp` and Diagnostics.

Status shows on **Settings → Diagnostics** (the `RETICULUM:` line): the node's
address, whether WiFi is up, the peer count, and the last message.

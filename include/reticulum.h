// NinjaWatch — Reticulum Network Stack (microReticulum) integration.
//
// Stage 1 is only a feasibility gate: confirm the microReticulum C++ stack
// compiles and links against the pinned espressif32@6.5.0 toolchain
// (arduino-esp32 2.0.14, GCC 8.4.0) and fits the 4 MB nw slot. The real node
// bring-up — a persistent identity, a WiFi interface, announces and LXMF —
// follows in later stages. Everything here is compiled only when SQW_RETICULUM
// is defined (watch206 today), and reticulum.cpp is excluded from every other
// board's build via build_src_filter in platformio.ini.
#pragma once
#if defined(SQW_RETICULUM)
namespace Ret {
// Present so later stages have a call site; stage 1 does nothing at runtime.
void begin();
}
#endif

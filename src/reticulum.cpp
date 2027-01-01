// NinjaWatch — Reticulum Network Stack (microReticulum) integration. See
// include/reticulum.h for the staged plan.
//
// Stage 1 (this file today): a compile/fit probe. Including the master header
// makes PlatformIO compile and link the whole microReticulum stack — plus its
// ArduinoJson, MsgPack, Crypto and microStore dependencies — against the pinned
// espressif32@6.5.0 toolchain (arduino-esp32 2.0.14, GCC 8.4.0). If the
// watch206 CI job goes green, the stack is toolchain-compatible and fits the
// 4 MB nw slot, and stage 2 (persistent identity + WiFi interface) can begin.
// If it fails to compile, we have a toolchain decision to make before going
// further, rather than having built a node on a foundation that can't ship.
#if defined(SQW_RETICULUM)

#include "reticulum.h"
#include <microReticulum.h>   // master header: pulls in the whole RNS C++ stack

namespace Ret {

void begin() {
    // Stage 1 does nothing at runtime. The <microReticulum.h> include above is
    // what matters: it makes PlatformIO compile every microReticulum (and
    // dependency) source through GCC 8.4.0, which is the toolchain gate. The
    // real API (Reticulum::start, Identity, Destination, interfaces) is used in
    // stage 2, once we know the stack compiles — so nothing here guesses at a
    // constructor signature and risks a failure unrelated to the toolchain.
}

}  // namespace Ret

#endif  // SQW_RETICULUM

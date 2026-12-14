#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// 1024-byte POD shared memory ABI between anonGameTools (x64) and rgss_bridge_x86.dll (x86).

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>

static constexpr uint32_t kRgssBridgeMagic   = 0x41475452u; // 'AGTR'
static constexpr uint32_t kRgssBridgeVersion = 1u;

struct alignas(8) RgssBridgeSharedState {
    uint32_t magic;                  // 0..3
    uint32_t version;                // 4..7
    uint32_t serverPort;             // 8..11   TranslationServer port (default 6800)
    volatile LONG enabledFlag;       // 12..15  1=translation on, 0=off
    volatile LONG unloadFlag;        // 16..19  1=request unload and exit worker threads
    volatile LONG hooksReadyFlag;    // 20..23  1=Ruby hooks installed on main thread
    volatile LONG errorCode;         // 24..27  0=ok, non-zero=diagnostic error code
    volatile LONG cacheHits;         // 28..31  stats: cache hits
    volatile LONG translatedCount;   // 32..35  stats: newly translated entries
    uint32_t reserved0;              // 36..39
    char sessionId[64];              // 40..103   X-UnityTools-Translation-Session
    char translationToken[128];      // 104..231  X-UnityTools-Translation-Token
    char rgssDllName[64];            // 232..295  RGSS DLL basename from Game.ini (e.g. "RGSS301.dll")
    uint32_t hostPid;                // 296..299  PID of host process for auto-unload watchdog; 0 = disabled
    char reservedTail[724];          // 300..1023 reserved padding to 1024 bytes
};

static_assert(sizeof(RgssBridgeSharedState) == 1024, "RgssBridgeSharedState must be 1024 bytes");

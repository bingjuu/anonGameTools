#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// 1024-byte POD shared memory ABI between anonGameTools (x64) and native_text_bridge_{x64,x86}.dll.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>

static constexpr uint32_t kNativeTextMagic   = 0x4147544Eu; // 'AGTN'
static constexpr uint32_t kNativeTextVersion = 1u;

struct alignas(8) NativeTextSharedState {
    uint32_t magic;                  // 0..3
    uint32_t version;                // 4..7
    uint32_t serverPort;             // 8..11   TranslationServer port (default 6800)
    volatile LONG enabledFlag;       // 12..15  1=enabled, 0=disabled
    volatile LONG unloadFlag;        // 16..19  1=request graceful unload
    volatile LONG hooksReadyFlag;    // 20..23  1=GDI/DWrite hooks installed & active
    volatile LONG syncWaitMs;        // 24..27  bounded sync-wait ms (default 1200; 0=async prefetch only)
    volatile LONG charsetPatchFlag;  // 28..31  1=rewrite SHIFTJIS_CHARSET(128)->GB2312/DEFAULT
    volatile LONG errorCode;         // 32..35  0=ok, non-zero=diagnostic error code
    volatile LONG cacheHits;         // 36..39  stats: O(1) cache hits
    volatile LONG translatedCount;   // 40..43  stats: newly translated entries
    uint32_t reserved0;              // 44..47
    char sessionId[64];              // 48..111   X-UnityTools-Translation-Session
    char translationToken[128];      // 112..239  X-UnityTools-Translation-Token
    uint32_t hostPid;                // 240..243  PID of host process for auto-unload watchdog; 0 = disabled
    char reservedTail[780];          // 244..1023 reserved padding to 1024 bytes
};

static_assert(sizeof(NativeTextSharedState) == 1024, "NativeTextSharedState must be 1024 bytes");

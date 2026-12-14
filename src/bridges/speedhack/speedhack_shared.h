#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// 64-byte POD shared memory ABI between anonGameTools (x64) and speedhack_x64/x86.dll.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <cstring>

static constexpr uint32_t kSpeedhackSharedMagic   = 0x41475453u; // 'AGTS'
static constexpr uint32_t kSpeedhackSharedVersion = 1u;

struct alignas(8) SpeedhackSharedState {
    uint32_t magic;                  // 0..3
    uint32_t version;                // 4..7
    volatile LONG64 multiplierBits;  // 8..15 (IEEE-754 double bit-cast for atomic x86+x64 access)
    volatile LONG generation;        // 16..19 (incremented by host on every speed change)
    volatile LONG unloadFlag;        // 20..23 (set to 1 by host on detach)
    volatile LONG activeFlag;        // 24..27 (set to 1 by DLL once MinHook hooks are active)
    uint32_t hostPid;                // 28..31 (PID of host process for auto-unload watchdog; 0 = disabled)
    uint32_t reserved[8];            // 32..63
};

static_assert(sizeof(SpeedhackSharedState) == 64, "SpeedhackSharedState must be exactly 64 bytes");

inline double speedhackLoadMultiplier(const SpeedhackSharedState *s)
{
    if (!s) return 1.0;
    const LONG64 bits = InterlockedCompareExchange64(
        const_cast<volatile LONG64 *>(&s->multiplierBits), 0, 0);
    double val = 1.0;
    static_assert(sizeof(val) == sizeof(bits), "double must be 64-bit");
    std::memcpy(&val, &bits, sizeof(val));
    return val;
}

inline void speedhackStoreMultiplier(SpeedhackSharedState *s, double val)
{
    if (!s) return;
    LONG64 bits = 0;
    std::memcpy(&bits, &val, sizeof(bits));
    InterlockedExchange64(&s->multiplierBits, bits);
}

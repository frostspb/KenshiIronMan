#pragma once

// Internal interface shared between tracer_hooks.cpp (detours) and
// tracer_state.cpp (pulse / snapshot / one-time dumps). Not part of the
// public plugin surface.

#if KENSHI_IRONMAN_TRACER

#include <intrin.h>  // _ReturnAddress

#include "klog.h"    // permanent log module (D15): the tracer builds on it

// SDK headers are not warning-free at /W4 (C4100/C4127/C4482 and the
// C4481/C4512/C4091/C4005 storm from the ogre/mygui/SDK chains); same guard as plugin.cpp.
#pragma warning(push)
#pragma warning(disable: 4100 4127 4482 4481 4512 4091 4005)
#include <string>
#include <kenshi/util/lektor.h>
#include <kenshi/SaveInfo.h>
#pragma warning(pop)

namespace tracer
{
    // printf-style log line with the standard tracer prefix:
    //   [+<seconds since plugin start> tid=<id> callerRVA=0x...] <func>: <message>
    // 'caller' is the return address captured in the detour (_ReturnAddress()).
    // NULL caller (snapshot / dumps / pulses) prints callerRVA=0x0.
    // Thin forwarder onto klog::vline (D15): the [+seconds] clock and the line
    // format live in the permanent log module now; initTiming() moved there too.
    void logf(void* caller, const char* func, const char* fmt, ...);

    // Called by the pulse-source detours (D2; D3 moved to the tick hub, D14)
    // Owns: first-call "tick source alive" markers, the 5 s state snapshot
    // and the one-time dumps. Thread-safe (internal mutex).
    void pulse(const char* source);

    // Dumps up to 60 SaveInfo entries from a scanGames result (after the original).
    void dumpSaveList(const char* func, const lektor<SaveInfo>& list);

    // Counter for GameWorld::removeFromUpdateListMain(Character*) calls that
    // did NOT involve a player-faction character (C4: "others as a counter").
    void bumpNonPlayerRemoval();
    unsigned nonPlayerRemovals();
}

// Captures the detour's return address (= the game caller) at the call site.
// MSVC's traditional preprocessor swallows the trailing comma when
// __VA_ARGS__ is empty, so TRACER_LOG("func", "msg") is valid.
#define TRACER_LOG(func, ...) ::tracer::logf(_ReturnAddress(), (func), __VA_ARGS__)

#endif // KENSHI_IRONMAN_TRACER

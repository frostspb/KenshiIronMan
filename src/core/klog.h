#pragma once

// Permanent log module (PLAN.md D15, Step 2.0).
//
// The single logging choke point of the plugin. It owns the [+seconds] clock
// and the standard line format
//   [+<seconds since plugin start> tid=<id> callerRVA=0x...] <func>: <message>
// The Step 1 tracer builds its TRACER_LOG macro on top of it, and the Step 8
// release `debug_log` config switch will gate exactly this module (D12).
// Line format is identical to the Step 1 tracer output on purpose: the
// offline callerRVA resolution against RE_Kenshi\RVAs\Steam_1.0.65.br keeps
// working for both tracer and sensor lines.

#include <stdarg.h>

namespace klog
{
    // Called once from startPlugin(): starts the [+seconds] clock.
    void initTiming();

    // printf-style log line with the standard prefix. 'caller' is the return
    // address captured in a detour (_ReturnAddress()); NULL for code that runs
    // outside a detour (sensor polls, snapshots) -> callerRVA=0x0.
    void line(void* caller, const char* func, const char* fmt, ...);

    // va_list variant: lets the tracer forward its already-unpacked args.
    void vline(void* caller, const char* func, const char* fmt, va_list args);
}

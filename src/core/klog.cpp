// Permanent log module (PLAN.md D15, Step 2.0): implementation.
//
// Moved from tracer_state.cpp without any change in behaviour or line format
// (the Step 1 traces must stay comparable against the new log). Not gated by
// KENSHI_IRONMAN_TRACER: release builds keep this module, gated later by the
// Step 8 `debug_log` config switch.

#include "klog.h"

#pragma warning(push)
#pragma warning(disable: 4100 4127 4482 4481 4512 4091 4005)
#include <Debug.h> // DebugLog (KenshiLib, free function)
#pragma warning(pop)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <stdio.h>

namespace klog {

namespace {

// [+seconds] clock origin, set by initTiming() from startPlugin().
DWORD s_startTick = 0;

} // namespace

void initTiming()
{
    s_startTick = GetTickCount();
}

void vline(void* caller, const char* func, const char* fmt, va_list args)
{
    char msg[1024];
    _vsnprintf_s(msg, sizeof(msg), _TRUNCATE, fmt, args);

    // callerRVA = return address of the detour - module base of kenshi_x64.exe.
    // Best effort: a caller inside another module (KenshiLib etc.) yields a
    // meaningless number; resolve names offline against Steam_1.0.65.br.
    const unsigned long long rva = caller
        ? (unsigned long long)((char*)caller - (char*)GetModuleHandleW(NULL))
        : 0;

    char line[1408];
    const double seconds = (double)(GetTickCount() - s_startTick) / 1000.0;
    _snprintf_s(line, sizeof(line), _TRUNCATE,
        "[+%.3f tid=%lu callerRVA=0x%I64x] %s: %s",
        seconds, GetCurrentThreadId(), rva, func, msg);

    DebugLog(line);
}

void line(void* caller, const char* func, const char* fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vline(caller, func, fmt, args);
    va_end(args);
}

} // namespace klog

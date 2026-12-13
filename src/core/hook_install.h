#pragma once

// Shared one-hook installer (Step 8.1b dedup): the former identical
// addOneHook copies in tracer_hooks.cpp and ironman_gate.cpp, one log
// prefix each. owner = "tracer" / "gate" (used in the failure log line).

namespace hook_install
{
    // Returns 0 on success, 1 when KenshiLib::AddHook reports FAIL
    // (an ErrorLog line is written by the shared implementation).
    int add(const char* owner, const char* name, void* target,
            void* detour, void** original);
}

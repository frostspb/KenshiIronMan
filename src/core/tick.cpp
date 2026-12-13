// Permanent tick hub (PLAN.md D14, Step 2.0): implementation.
//
// The single detour on GameWorld::_NV_mainLoop_GPUSensitiveStuff. The Step 1
// tracer's D3 detour was removed from tracer_hooks.cpp and now lives HERE
// (one detour per game function, forever). Note: the world tick does not run
// on the title screen (Step 1 finding) - no ticks in the main menu; harmless
// for Step 2, relevant for Steps 4 and 6.

#include "tick.h"
#include "death_sensor.h"
#include "ironman_gate.h"

#if KENSHI_IRONMAN_TRACER
#include "tracer_internal.h"
#endif

#pragma warning(push)
#pragma warning(disable: 4100 4127 4482 4481 4512 4091 4005)
#include <Debug.h>          // DebugLog / ErrorLog (free functions)
#include <core/Functions.h> // KenshiLib::AddHook / GetRealAddress
#include <kenshi/GameWorld.h>
#pragma warning(pop)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace {

// GameWorld::_NV_mainLoop_GPUSensitiveStuff(float) - the gameplay frame tick
// on the MAIN thread. Virtual functions are hooked through their non-virtual
// _NV_ twins (GetRealAddress does not work with vtables).
void (*orig_gwMainLoopGPU)(GameWorld*, float);

void hook_gwMainLoopGPU(GameWorld* self, float time)
{
    (void)time; // meaning undocumented in the SDK; timing uses GetTickCount()
    orig_gwMainLoopGPU(self, time);

#if KENSHI_IRONMAN_TRACER
    // Tracer pulse (snapshots, one-time dumps) - compiled out in release.
    tracer::pulse("GameWorld::mainLoop_GPUSensitiveStuff");
#endif

    // Death sensor poll (Step 2, log-only). All sensor state lives on the
    // main thread - no mutex needed (call chain is single-threaded here).
    death_sensor::onGameTick();

    // Ironman gate (Step 3): passport finalization after a completed
    // autosave (waits for SaveFileSystem to become idle). No-op otherwise.
    ironman_gate::onGameTick();
}

} // namespace

namespace tick {

bool install()
{
    if (KenshiLib::AddHook((void*)KenshiLib::GetRealAddress(&GameWorld::_NV_mainLoop_GPUSensitiveStuff),
            (void*)hook_gwMainLoopGPU, (void**)&orig_gwMainLoopGPU) == KenshiLib::SUCCESS)
    {
        return true;
    }
    ErrorLog("KenshiIronMan tick hub: hook on GameWorld::_NV_mainLoop_GPUSensitiveStuff FAILED.");
    return false;
}

} // namespace tick

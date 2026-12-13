#pragma once

// Permanent tick hub (PLAN.md D14, Step 2.0).
//
// Owns the ONE detour on GameWorld::_NV_mainLoop_GPUSensitiveStuff (the
// gameplay frame tick on the main thread, validated in Step 1). After the
// original returns it dispatches, in order:
//   1. tracer::pulse(...)      (only while KENSHI_IRONMAN_TRACER is ON)
//   2. death_sensor::onGameTick()
// Steps 5-7 (autosave timer, deferred actions) will subscribe to this same
// hub. A second hook is never added to an already hooked address.

namespace tick
{
    // Installs the hub hook through KenshiLib::AddHook. Call exactly once
    // from startPlugin() after the version check; game globals may be null.
    // Returns false only when the hub hook itself failed.
    bool install();
}

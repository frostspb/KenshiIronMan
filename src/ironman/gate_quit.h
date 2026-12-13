#pragma once

// gate_quit.h (Step 8.2 split out of ironman_gate.cpp): the deferred
// Save & Quit state machine (Step 6, 0.7.9/0.7.10) and the quit-path hooks.
//
// Chain (verified byte-exact against traces/step6_078_stack.txt):
//   Esc menu "Quit" -> pause-menu confirmExit -> messageBox "Are you sure
//   you want to exit?" -> "Yes" = id 2 -> pause-menu onExitConfirmed(int)
//   (raw RVA 0x913050) sets the engine quit flag -> the next Ogre frame
//   callback tears the world down (SaveFileSystem::cleanup full=1) ->
//   main() returns -> CRT atexit -> ForgottenGUI::shutDown.
// With an active run the CONFIRMED quit is consumed; the machine issues
// the run save on the next world tick (STILL PAUSED, 0.7.10), waits for
// the passport finalizer, then re-issues the original (guarded) - the
// engine quits on its next frame exactly like vanilla.

namespace ironman_gate
{
namespace gate_quit
{
    // Installs the quit-path hooks (ForgottenGUI::shutDown + the raw
    // onExitConfirmed hook). Called from ironman_gate::install().
    // Returns false when a hook (or the quit-handler address
    // verification) failed.
    bool installQuitHooks();

    // Drives the QuitPhase machine from the gate's onGameTick(). Must run
    // FIRST: while a quit is in flight no other tick business may
    // interfere. Returns true when the tick is consumed (the quit
    // confirmation was re-issued - the engine quits on its next frame).
    bool onQuitTick();

    // Called by the gate on entering a session: resets the per-session
    // "a Save & Quit completed in this session" bookkeeping.
    void onSessionStart();
}
}

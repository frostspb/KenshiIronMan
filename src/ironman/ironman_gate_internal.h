#pragma once

// Internal shared state of the ironman gate (Step 8.2 split of the former
// 1870-line ironman_gate.cpp):
//   ironman_gate.cpp - session state machine + save/load hooks (definitions)
//   gate_quit.cpp    - Step 6 Save & Quit machine + quit-path hooks
//   gate_ui.cpp      - Step 6.5 modal message boxes
// NOT a public API - the public face is ironman_gate.h. DLL-internal
// linkage only (nothing here is __declspec(dllexport)ed).

#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

class SaveManager;

namespace ironman_gate
{

// Session state machine (D16; see ironman_gate.h for the transition map).
enum GateState
{
    STATE_MAIN_MENU = 0,
    STATE_LOADING,
    STATE_IN_SESSION,
    // Step 7 (0.8.0): death confirmed by the sensor. The player stays in
    // the world watching (canonical Kenshi permadeath) - only ALL saving
    // is blocked and the run is DEAD in the registry.
    STATE_DEAD
};

// --- session state (defined in ironman_gate.cpp) ---
extern GateState   s_state;
extern std::string s_runId;          // empty = legacy session (D17)
extern std::string s_slotName;       // save folder name of the run
extern std::string s_createdUtc;
extern bool        s_passportWritten;
// Save authorization (Q3): set only by our detour of SaveManager::save
// when it forwards an autosave; cleared on the tick that completes it.
extern bool        s_saveAuthorized;
// Passport finalization (set when a run-slot autosave completed).
extern bool        s_pendingFinalize;
// Step 5: periodic autosave timer (0 = disarmed); quit machine disarms it.
extern DWORD       s_nextAutoSaveAt;
// HUD throttle (shared: gate_quit bypasses it for "saving before quit").
extern DWORD       s_lastHudTick;
extern const DWORD c_hudThrottleMs;

// --- helpers (defined in ironman_gate.cpp) ---
const char* stateName(GateState s);
void hud(const char* text);                  // throttled HUD message
bool rosterReady();                          // first roster row exists
void ensureRunSlotNamed(void* caller);       // Step 6.2 slot name from the leader

// Hook original owned by ironman_gate.cpp, used by gate_quit.cpp (the
// Save & Quit exit save reuses the redirected autosave path).
extern void (*orig_save)(SaveManager*, const std::string&, bool);

} // namespace ironman_gate

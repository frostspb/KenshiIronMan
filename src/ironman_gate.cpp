// Ironman gate (PLAN.md Step 3/4, D16): implementation.
//
// Step 4 addition: menu Load / Continue / Import (R5) - the load/import
// detours run judgeMenuLoad() BEFORE the original (block = original not
// called, the menu stays up); execute re-checks as defense in depth.
//
// Step 5 addition (0.6.0-autosave): periodic autosave timer. The 12th hook
// SaveManager::updateAutoSave moved here from src/tracer_hooks.cpp (tracer
// 20 -> 19, gate 11 -> 12, hub 1 = 32 total, D14 kept): in an ironman
// session the original is NOT called (vanilla timer frozen, one log line on
// the transition); own timer in onGameTick() calls orig_save(slot, true).
//
// 12 permanent hooks (one detour per address, D14):
//   SaveManager::save, load(SaveInfo), load(string), saveGame, newGame,
//   import, execute, showSave, showLoad, showImport, TitleScreen::_NV_show.
// The first 10 moved from src/tracer_hooks.cpp; their tracer log lines stay
// inside this file under #if KENSHI_IRONMAN_TRACER. Gate decisions are
// logged unconditionally through klog ("GATE ..." lines) so the in-game test
// run of scenario A-G can validate the state machine in release builds too.
//
// Session-start detection (verified against the Step 1 traces):
//   - execute signal 4 (NEWGAME) ALWAYS starts a new session;
//   - execute signals 2/3 (LOADGAME/IMPORTGAME) start one only while the
//     title screen is up at the execute BEFORE point (au->titleScreen != 0,
//     nulled mid-pipeline by deleteTitleScreen) or the _NV_show(true) flag.
// Quit-to-menu is still unobserved: every decision line logs signal, delay,
// the title pointer, the flag and the state so scenario F reveals the truth.
//
// All state lives on the main thread (execute/save/load run there); no mutex.

#include "ironman_gate.h"
#include "ironman_passport.h"
#include "klog.h"
#include "death_sensor.h"

#if KENSHI_IRONMAN_TRACER
#include "tracer_internal.h"
#endif

#include <intrin.h> // _ReturnAddress

#pragma warning(push)
#pragma warning(disable: 4100 4127 4482 4481 4512 4091 4005)
#include <Debug.h>          // DebugLog / ErrorLog (free functions)
#include <core/Functions.h> // KenshiLib::AddHook / GetRealAddress
#include <kenshi/Globals.h>
#include <kenshi/SaveManager.h>
#include <kenshi/SaveFileSystem.h>
#include <kenshi/GameWorld.h>
#include <kenshi/KingOfRenderThread.h>
#include <kenshi/OptionsHolder.h>
#include <kenshi/gui/TitleScreen.h>
#include <kenshi/gui/ForgottenGUI.h>
#pragma warning(pop)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <string>

namespace ironman_gate {

namespace {

// ------------------------------------------------------------------ state

enum GateState
{
    STATE_MAIN_MENU = 0,
    STATE_LOADING,
    STATE_IN_SESSION
    // STATE_DEAD reserved for Step 7
};

const char* stateName(GateState s)
{
    switch (s)
    {
    case STATE_MAIN_MENU:  return "MAIN_MENU";
    case STATE_LOADING:    return "LOADING";
    case STATE_IN_SESSION: return "IN_SESSION";
    default:               return "?";
    }
}

GateState  s_state       = STATE_MAIN_MENU;
bool       s_menuShown   = false;   // set by TitleScreen::_NV_show(true)

// Active run identity (empty runId = legacy session, D17 / Q7).
std::string s_runId;
std::string s_slotName;             // save folder name of the run
std::string s_createdUtc;
bool        s_passportWritten = false;

// Save authorization (Q3): set only by our detour of SaveManager::save when
// it forwards an autosave; cleared on the tick that completes the save.
bool s_saveAuthorized = false;

// Passport finalization (set when a run-slot autosave completed).
bool  s_pendingFinalize = false;
DWORD s_finalizeSince   = 0;

// Real on-disk target of the last save, captured by the saveGame hook
// (location + name = the slot folder the passport must be written into).
std::string s_saveDir;

// HUD message throttling (max one per 1500 ms).
DWORD s_lastHudTick = 0;

// Intro HUD message: shown ~3.5 s AFTER entering a session so the location
// banner (which the game draws on session start) does not cover it. Zero = none pending.
DWORD s_introHudAt = 0;

// Step 5: periodic autosave timer (own timer, R3). Zero = disarmed (menu,
// legacy session, or a save in flight - re-armed by the completing tick).
DWORD s_nextAutoSaveAt = 0;
DWORD s_timerIntervalMs = 0;
// One-shot log flag: "vanilla autosave timer frozen" (updateAutoSave fires
// every frame; the line must appear once per ironman session).
bool s_vanillaTimerFrozen = false;

const DWORD c_hudThrottleMs    = 1500;
const DWORD c_introHudDelayMs  = 3500;
const DWORD c_finalizeTimeoutMs = 30000;

// ------------------------------------------------------------------ helpers

void hud(const char* text)
{
    const DWORD now = GetTickCount();
    if (now - s_lastHudTick < c_hudThrottleMs)
        return;
    s_lastHudTick = now;
    GameWorld* gw = ou; // kenshi/Globals.h: ou = GameWorld*
    if (gw == 0)
        return;
    gw->showPlayerAMessage(std::string(text), false);
}

// dir + separator + name, tolerating a missing/extra trailing separator.
std::string joinDir(const std::string& dir, const std::string& name)
{
    if (dir.empty())
        return name;
    const char last = dir[dir.size() - 1];
    if (last == '\\' || last == '/')
        return dir + name;
    return dir + "\\" + name;
}

// ------------------------------------------------------------------ Step 5

// Interval = options->autosavetime (minutes), clamped to 1..60; fallback
// 10 min when options is unavailable or the value is invalid (a NaN also
// fails both comparisons). options->autosave on/off is IGNORED by design:
// the gate requirement is that the timer works regardless of the vanilla
// autosave settings.
DWORD autoSaveIntervalMs()
{
    float minutes = 10.0f;
    if (options != 0)
        minutes = options->autosavetime;
    if (!(minutes >= 1.0f && minutes <= 60.0f))
        minutes = 10.0f;
    return static_cast<DWORD>(minutes * 60000.0f);
}

// (Re-)arms the periodic autosave timer from now (like vanilla, which
// restarts its timer on session start and after every completed save).
void armAutoSaveTimer()
{
    s_timerIntervalMs = autoSaveIntervalMs();
    s_nextAutoSaveAt = GetTickCount() + s_timerIntervalMs;
}

// Clears the Step 5 context (timer disarmed, freeze line re-armed).
void resetAutoSaveContext()
{
    s_nextAutoSaveAt = 0;
    s_timerIntervalMs = 0;
    s_vanillaTimerFrozen = false;
}

// ------------------------------------------------------------------ Step 4

// Menu load verdict (R5). Blocking point = the load/import detours BEFORE
// the original (original NOT called -> execute(2/3) never armed -> the menu
// stays up); execute repeats the check as defense in depth.
enum LoadVerdict
{
    LOAD_ALLOW_RUN = 0,     // valid lock, run not DEAD: run resumed
    LOAD_ALLOW_LEGACY,      // no lock and no registry line: D17 legacy save
    LOAD_BLOCK_DEAD,        // valid lock but the run is DEAD in the registry
    LOAD_BLOCK_TAMPERED     // no lock, but a registry line exists for the slot
};

const char* verdictName(LoadVerdict v)
{
    switch (v)
    {
    case LOAD_ALLOW_RUN:     return "ALLOW_RUN";
    case LOAD_ALLOW_LEGACY:  return "ALLOW_LEGACY";
    case LOAD_BLOCK_DEAD:    return "BLOCK_DEAD";
    case LOAD_BLOCK_TAMPERED: return "BLOCK_TAMPERED";
    default:                 return "?";
    }
}

// Lock must be pre-read by the caller (slot folder = location or
// userSavePath + name). Lock valid + DEAD -> blocked; lock valid + ALIVE ->
// allowed; lock valid + NOT_FOUND -> allowed (warning logged by the caller;
// registry-deletion desync check = Step 6.3); lock missing + registry line
// for the slot -> tampered (hand-deleted lock) -> blocked; neither ->
// legacy (D17).
LoadVerdict judgeMenuLoad(const ironman_passport::LockData& lock,
                          const std::string& slot)
{
    if (lock.valid)
    {
        const ironman_passport::RunStatus st =
            ironman_passport::runStatusByRunId(lock.runId);
        if (st == ironman_passport::RUN_DEAD)
            return LOAD_BLOCK_DEAD;
        return LOAD_ALLOW_RUN; // ALIVE, or NOT_FOUND until 6.3
    }
    if (ironman_passport::runStatusBySlot(slot) != ironman_passport::RUN_NOT_FOUND)
        return LOAD_BLOCK_TAMPERED;
    return LOAD_ALLOW_LEGACY;
}

bool verdictBlocks(LoadVerdict v)
{
    return v == LOAD_BLOCK_DEAD || v == LOAD_BLOCK_TAMPERED;
}

// verdict-specific reason text for the GATE BLOCK lines.
const char* verdictReason(LoadVerdict v)
{
    return v == LOAD_BLOCK_DEAD
        ? "run is DEAD in the registry"
        : "ironman.lock missing while its registry line still exists";
}

// Shared execute-level session start for signal 2/3: from the main menu AND
// an in-session LEGACY load of another save (Esc-Load, owner 2026-12-11).
// Vets the slot (R5), adopts the ironman run or stays legacy, moves to
// LOADING. Returns false when blocked (signal/delay already zeroed).
bool adoptLoadedSession(void* caller, SaveManager* self, int signal)
{
    const std::string slot = self->name;
    std::string dir = self->location;
    if (dir.empty())
        dir = self->userSavePath;
    const std::string slotDir = joinDir(dir, slot);
    const ironman_passport::LockData lock = ironman_passport::readLock(slotDir);
    const LoadVerdict verdict = judgeMenuLoad(lock, slot);
    if (verdictBlocks(verdict))
    {
        self->signal = 0;
        self->delay = 0;
        klog::line(caller, "GATE BLOCK",
            "execute(signal=%d) slot=\"%s\" blocked: verdict=%s (%s)",
            signal, slot.c_str(), verdictName(verdict), verdictReason(verdict));
        return false;
    }
    if (lock.valid)
    {
        // An ironman run: hand over its RunID.
        s_runId = lock.runId;
        s_slotName = slot;
        s_createdUtc = lock.createdUtc;
        s_passportWritten = true;
        s_saveDir = slotDir;
        klog::line(caller, "GATE",
            "%s: ironman run resumed slot=%s run_id=%s",
            signal == 2 ? "LOADGAME" : "IMPORTGAME",
            slot.c_str(), s_runId.c_str());
    }
    else
    {
        // Legacy save: NOT adopted (D17) - vanilla session.
        s_runId.clear();
        s_slotName.clear();
        s_createdUtc.clear();
        s_passportWritten = false;
        s_saveDir.clear();
        klog::line(caller, "GATE",
            "%s: legacy session (no ironman.lock in \"%s\"), not adopted",
            signal == 2 ? "LOADGAME" : "IMPORTGAME",
            slotDir.c_str());
    }
    s_saveAuthorized = false;
    s_pendingFinalize = false;
    resetAutoSaveContext();
    s_state = STATE_LOADING;
    return true;
}

// One GATE decision line per menu-load check. Feedback in the main menu is
// log only for now (owner 2026-12-11); messageBox moves to Step 6 polish.
bool checkMenuLoad(void* caller, const char* via, const std::string& dir,
                   const std::string& slot)
{
    const std::string slotDir = joinDir(dir, slot);
    const ironman_passport::LockData lock = ironman_passport::readLock(slotDir);
    const LoadVerdict v = judgeMenuLoad(lock, slot);
    if (verdictBlocks(v))
    {
        klog::line(caller, "GATE BLOCK",
            "menu load via %s slot=\"%s\" blocked: verdict=%s (%s)",
            via, slot.c_str(), verdictName(v), verdictReason(v));
        return false;
    }
    klog::line(caller, "GATE", "menu load via %s slot=\"%s\" verdict=%s%s",
        via, slot.c_str(), verdictName(v),
        (v == LOAD_ALLOW_RUN && lock.valid
         && ironman_passport::runStatusByRunId(lock.runId)
            == ironman_passport::RUN_NOT_FOUND)
            ? " (WARNING: no registry line for this run_id - allowed until 6.3)" : "");
    return true;
}

// LOADING -> IN_SESSION: the original execute returned with the signal back
// to 0 - the load/new-game pipeline has finished. May happen on the same
// execute that started the session or on the completing (delay 1 -> 0) one.
// NEWGAME (execute signal 4): starts a fresh run. Works from the main menu
// AND from the pause menu (owner's decision 2026-12-11): an in-session new
// game resets the current session context (the old run is simply abandoned;
// its passport stays on disk untouched) and moves to LOADING of the new run.
void startNewRun(void* caller, bool fromPauseMenu)
{
    s_runId = ironman_passport::newRunId();
    s_slotName = ironman_passport::makeSlotName();
    s_createdUtc = ironman_passport::utcNowIso();
    s_passportWritten = false;
    s_saveAuthorized = false;
    s_pendingFinalize = false;
    s_introHudAt = 0;
    s_saveDir.clear();
    resetAutoSaveContext();
    s_state = STATE_LOADING;
    death_sensor::reset();
    klog::line(caller, "GATE",
        "NEWGAME%s: new run started run_id=%s slot=%s",
        fromPauseMenu ? " (from pause menu, session reset)" : "",
        s_runId.c_str(), s_slotName.c_str());
}

void enterSession(void* caller)
{
    s_state = STATE_IN_SESSION;
    death_sensor::reset();
    resetAutoSaveContext();
    // The intro HUD message is deferred (c_introHudDelayMs): the game's own
    // location banner covers the HUD right after a session starts. Ironman
    // runs only (owner 2026-12-11): a legacy session is vanilla. The Step 5
    // periodic autosave timer is armed here as well (run only).
    if (!s_runId.empty())
    {
        s_introHudAt = GetTickCount() + c_introHudDelayMs;
        armAutoSaveTimer();
        klog::line(caller, "GATE",
            "periodic autosave timer armed: interval=%us",
            (unsigned)(s_timerIntervalMs / 1000));
    }
    klog::line(caller, "GATE", "session active: state=IN_SESSION run=%d slot=\"%s\"",
        s_runId.empty() ? 0 : 1, s_slotName.c_str());
}

// Ends the current session context (title screen shown again).
void resetSession()
{
    s_runId.clear();
    s_slotName.clear();
    s_createdUtc.clear();
    s_passportWritten = false;
    s_saveAuthorized = false;
    s_pendingFinalize = false;
    s_introHudAt = 0;
    s_saveDir.clear();
    resetAutoSaveContext();
    death_sensor::reset();
}

// ------------------------------------------------------------------ hooks

// SaveManager::save(const std::string&, bool autosave)
void (*orig_save)(SaveManager*, const std::string&, bool);
void hook_save(SaveManager* self, const std::string& name, bool autosave)
{
#if KENSHI_IRONMAN_TRACER
    TRACER_LOG("SaveManager::save", "name=\"%s\" autosave=%d", name.c_str(), autosave ? 1 : 0);
#endif
    if (s_state == STATE_IN_SESSION && !s_runId.empty())
    {
        if (!autosave)
        {
            // F5 / Esc -> Save. Manual vs autosave is decided ONLY by this
            // bool (flags 0x1 is sticky for the session, D16).
            klog::line(_ReturnAddress(), "GATE BLOCK",
                "manual save(name=\"%s\") blocked in session", name.c_str());
            hud("Ironman: manual saves are blocked in this session.");
            return; // original NOT called: autoSaveTimer stays untouched
        }
        // Periodic autosave / Step 5 timer / RE_Kenshi emergency save:
        // redirect into the run's single slot (R1 / R3).
        klog::line(_ReturnAddress(), "GATE",
            "autosave redirected: \"%s\" -> slot \"%s\"", name.c_str(), s_slotName.c_str());
        orig_save(self, s_slotName, true);
        s_saveAuthorized = true;
        return;
    }
    if (s_state == STATE_IN_SESSION)
    {
        // LEGACY session (owner 2026-12-11): vanilla behaviour - manual AND
        // automatic saves pass through unchanged, logged only. R2 applies
        // only to sessions with an active ironman run.
        klog::line(_ReturnAddress(), "GATE",
            "legacy save passed through unchanged: \"%s\" autosave=%d",
            name.c_str(), autosave ? 1 : 0);
        orig_save(self, name, autosave);
        s_saveAuthorized = true; // bookkeeping only (completion log below)
        return;
    }
    orig_save(self, name, autosave);
}

// SaveManager::load(const SaveInfo&, bool)
void (*orig_load_info)(SaveManager*, const SaveInfo&, bool);
void hook_load_info(SaveManager* self, const SaveInfo& s, bool resetPos)
{
#if KENSHI_IRONMAN_TRACER
    TRACER_LOG("SaveManager::load(SaveInfo)", "name=\"%s\" location=\"%s\" resetPos=%d",
        s.name.c_str(), s.location.c_str(), resetPos ? 1 : 0);
#endif
    if (s_state == STATE_IN_SESSION && !s_runId.empty())
    {
        klog::line(_ReturnAddress(), "GATE BLOCK",
            "load(SaveInfo \"%s\") blocked in session", s.name.c_str());
        hud("Ironman: loading is blocked during a session.");
        return;
    }
    // Step 4 (R5): menu Load / Continue AND legacy in-session loads pass the
    // passport check first. Original NOT called on a block -> the menu stays
    // (menu) / the running legacy session continues (in-session).
    {
        std::string dir = s.location;
        if (dir.empty() && self)
            dir = self->userSavePath;
        if (!checkMenuLoad(_ReturnAddress(), "load(SaveInfo)", dir, s.name))
            return;
    }
    orig_load_info(self, s, resetPos);
}

// SaveManager::load(const std::string&)
void (*orig_load_name)(SaveManager*, const std::string&);
void hook_load_name(SaveManager* self, const std::string& name)
{
#if KENSHI_IRONMAN_TRACER
    TRACER_LOG("SaveManager::load(string)", "name=\"%s\"", name.c_str());
#endif
    if (s_state == STATE_IN_SESSION && !s_runId.empty())
    {
        klog::line(_ReturnAddress(), "GATE BLOCK",
            "load(string \"%s\") blocked in session (F9)", name.c_str());
        hud("Ironman: loading is blocked during a session.");
        return;
    }
    // Step 4 (R5): F9 / named loads from the menu or a legacy session pass
    // the same passport check.
    if (self && !checkMenuLoad(_ReturnAddress(), "load(string)",
                               self->userSavePath, name))
        return;
    orig_load_name(self, name);
}

// SaveManager::saveGame(location, name) - captures the real on-disk target.
int (*orig_saveGame)(SaveManager*, const std::string&, const std::string&);
int hook_saveGame(SaveManager* self, const std::string& location, const std::string& name)
{
#if KENSHI_IRONMAN_TRACER
    TRACER_LOG("SaveManager::saveGame", "location=\"%s\" name=\"%s\"",
        location.c_str(), name.c_str());
#endif
    s_saveDir = joinDir(location, name);
    const int res = orig_saveGame(self, location, name);
    klog::line(_ReturnAddress(), "GATE",
        "saveGame -> \"%s\" returned %d", s_saveDir.c_str(), res);
    return res;
}

// SaveManager::newGame(startId) - logged; the session starts in execute (signal 4).
void (*orig_newGame)(SaveManager*, const std::string&);
void hook_newGame(SaveManager* self, const std::string& startId)
{
#if KENSHI_IRONMAN_TRACER
    TRACER_LOG("SaveManager::newGame", "startId=\"%s\"", startId.c_str());
#endif
    orig_newGame(self, startId);
}

// SaveManager::import(SaveInfo, flags)
void (*orig_import)(SaveManager*, const SaveInfo&, int);
void hook_import(SaveManager* self, const SaveInfo& s, int flags)
{
#if KENSHI_IRONMAN_TRACER
    TRACER_LOG("SaveManager::import", "name=\"%s\" location=\"%s\" flags=0x%x",
        s.name.c_str(), s.location.c_str(), flags);
#endif
    if (s_state == STATE_IN_SESSION && !s_runId.empty())
    {
        klog::line(_ReturnAddress(), "GATE BLOCK",
            "import(\"%s\") blocked in session", s.name.c_str());
        hud("Ironman: importing is blocked during a session.");
        return;
    }
    // Step 4 (R5): menu Import and legacy in-session imports pass the same
    // passport check (signal 3).
    {
        std::string dir = s.location;
        if (dir.empty() && self)
            dir = self->userSavePath;
        if (!checkMenuLoad(_ReturnAddress(), "import", dir, s.name))
            return;
    }
    orig_import(self, s, flags);
}

// SaveManager::execute() - THE single gate point (defense in depth, D16).
void (*orig_execute)(SaveManager*);
void hook_execute(SaveManager* self)
{
    void* caller = _ReturnAddress();
    const int signalBefore = self ? self->signal : 0;

    if (self && signalBefore != 0)
    {
        const int flagsBefore = self->flags;
        const int delayBefore = self->delay;
        const std::string nameBefore = self->name;

        klog::line(caller, "GATE",
            "execute: state=%s signal=%d flags=0x%x delay=%d name=\"%s\" location=\"%s\" "
            "title=%p menuFlag=%d run=%d authorized=%d",
            stateName(s_state), signalBefore, flagsBefore, delayBefore,
            nameBefore.c_str(), self->location.c_str(),
            (void*)((au && au->titleScreen) ? au->titleScreen : 0),
            s_menuShown ? 1 : 0, s_runId.empty() ? 0 : 1, s_saveAuthorized ? 1 : 0);

        bool blocked = false;

        if (s_state == STATE_IN_SESSION)
        {
            if (signalBefore == 4) // NEWGAME from the pause menu: allowed
            {
                startNewRun(caller, true);
            }
            else if (signalBefore == 1) // SAVEGAME
            {
                if (!s_runId.empty() && !s_slotName.empty())
                    self->name = s_slotName; // force the run slot (R1)

                if (!s_saveAuthorized && !s_runId.empty())
                {
                    // Q3: an execute(SAVEGAME) without a prior authorized
                    // save() is strictly blocked; the prefix logs callerRVA.
                    // A LEGACY session (owner 2026-12-11) saves freely.
                    self->signal = 0;
                    self->delay = 0;
                    blocked = true;
                    klog::line(caller, "GATE BLOCK",
                        "unauthorized execute(SAVEGAME) name=\"%s\" blocked (see callerRVA above)",
                        nameBefore.c_str());
                    hud("Ironman: this save was not authorized.");
                }
                else if (s_runId.empty())
                {
                    klog::line(caller, "GATE",
                        "legacy execute(SAVEGAME) name=\"%s\" allowed (no active run)",
                        nameBefore.c_str());
                }
            }
            else // LOADGAME / IMPORTGAME
            {
                if (s_runId.empty())
                {
                    // LEGACY session loading another save (Esc-Load menu):
                    // vet the slot and adopt the new context (an ironman
                    // save adopted here turns the session into a run).
                    blocked = !adoptLoadedSession(caller, self, signalBefore);
                }
                else
                {
                    // Ironman run: no loading during a session (R2).
                    self->signal = 0;
                    self->delay = 0;
                    blocked = true;
                    klog::line(caller, "GATE BLOCK",
                        "execute(signal=%d) load/import blocked in session", signalBefore);
                    hud("Ironman: loading is blocked during a session.");
                }
            }
        }
        else if (s_state == STATE_MAIN_MENU)
        {
            if (signalBefore == 4) // NEWGAME: always a new session
            {
                startNewRun(caller, false);
            }
            else if (signalBefore == 2 || signalBefore == 3)
            {
                const bool fromMenu = (au && au->titleScreen != 0) || s_menuShown;
                if (fromMenu)
                {
                    // Session start from the menu. Step 4: the R5 passport
                    // check first (the load/import detours already blocked
                    // the request; this is defense in depth).
                    blocked = !adoptLoadedSession(caller, self, signalBefore);
                }
                else
                {
                    // Should not happen (in-game loads run in IN_SESSION and
                    // were handled there); defense in depth.
                    self->signal = 0;
                    self->delay = 0;
                    blocked = true;
                    klog::line(caller, "GATE BLOCK",
                        "execute(signal=%d) without the title screen blocked", signalBefore);
                }
            }
        }

        orig_execute(self);

        // AFTER: state transition + completion bookkeeping.
        if (s_state == STATE_LOADING && self->signal == 0)
            enterSession(caller);
        if (!blocked && s_state == STATE_IN_SESSION && signalBefore == 1
            && delayBefore == 0 && self->signal == 0 && s_saveAuthorized)
        {
            // The completing tick (delay 1 -> 0 arming tick is called inside
            // save() and keeps signal set; it never reaches this branch).
            s_saveAuthorized = false;
            if (!s_runId.empty())
            {
                s_pendingFinalize = true;
                s_finalizeSince = GetTickCount();
                armAutoSaveTimer(); // Step 5: restart after a completed save
                klog::line(caller, "GATE",
                    "autosave completed in slot \"%s\": passport write pending",
                    s_slotName.c_str());
            }
            else
            {
                klog::line(caller, "GATE", "legacy save completed (no passport)");
            }
        }
        return;
    }

    // Idle execute (signal == 0, runs every frame). Only job here: if a
    // session start completed without our seeing a non-zero signal (e.g. the
    // pipeline nulled it between two ticks), close LOADING the same way.
    orig_execute(self);
    if (self && s_state == STATE_LOADING && self->signal == 0)
        enterSession(_ReturnAddress());
}

// SaveManager::updateAutoSave (Step 5, hook 12, moved from tracer_hooks):
// in an ironman session the original is NOT called - the vanilla autosave
// timer stays frozen (R3 is served by our own timer in onGameTick).
// updateAutoSave fires every frame from the world tick, so the freeze line
// is logged once per ironman session. Legacy session / menu: vanilla (D17).
// RE_Kenshi emergency saves are unaffected (they arrive via save(name,true)).
void (*orig_updateAutoSave)(SaveManager*);
void hook_updateAutoSave(SaveManager* self)
{
    if (s_state == STATE_IN_SESSION && !s_runId.empty())
    {
        if (!s_vanillaTimerFrozen)
        {
            s_vanillaTimerFrozen = true;
            klog::line(_ReturnAddress(), "GATE",
                "vanilla autosave timer frozen for the ironman run");
        }
        return; // original NOT called
    }
    const float timerBefore = self ? self->autoSaveTimer : 0.0f;
    orig_updateAutoSave(self);
#if KENSHI_IRONMAN_TRACER
    if (self && self->autoSaveTimer != timerBefore)
        TRACER_LOG("SaveManager::updateAutoSave", "autoSaveTimer %.3f -> %.3f (reset)",
            timerBefore, self->autoSaveTimer);
#endif
}

// Menu opens: blocked in-session (the original is not called, so the game
// never builds the save/load window at all).
void (*orig_showSave)(SaveManager*);
void hook_showSave(SaveManager* self)
{
    if (s_state == STATE_IN_SESSION && !s_runId.empty())
    {
        klog::line(_ReturnAddress(), "GATE BLOCK", "showSave blocked in session");
        hud("Ironman: manual saves are blocked in this session.");
        return;
    }
#if KENSHI_IRONMAN_TRACER
    TRACER_LOG("SaveManager::showSave", "save menu opened");
#endif
    orig_showSave(self);
}

void (*orig_showLoad)(SaveManager*);
void hook_showLoad(SaveManager* self)
{
    if (s_state == STATE_IN_SESSION && !s_runId.empty())
    {
        klog::line(_ReturnAddress(), "GATE BLOCK", "showLoad blocked in session");
        hud("Ironman: loading is blocked during a session.");
        return;
    }
#if KENSHI_IRONMAN_TRACER
    TRACER_LOG("SaveManager::showLoad", "load menu opened");
#endif
    orig_showLoad(self);
}

void (*orig_showImport)(SaveManager*);
void hook_showImport(SaveManager* self)
{
    if (s_state == STATE_IN_SESSION && !s_runId.empty())
    {
        klog::line(_ReturnAddress(), "GATE BLOCK", "showImport blocked in session");
        hud("Ironman: importing is blocked during a session.");
        return;
    }
#if KENSHI_IRONMAN_TRACER
    TRACER_LOG("SaveManager::showImport", "import menu opened");
#endif
    orig_showImport(self);
}

// TitleScreen::_NV_show(bool) - the title screen is (not) up. A session that
// sees the title again ends (context reset, MAIN_MENU); the flag backs the
// signal 2/3 menu test above.
void (*orig_title_show)(TitleScreen*, bool);
void hook_title_show(TitleScreen* self, bool on)
{
#if KENSHI_IRONMAN_TRACER
    TRACER_LOG("TitleScreen::_NV_show", "on=%d", on ? 1 : 0);
#endif
    s_menuShown = on;
    if (on && s_state != STATE_MAIN_MENU)
    {
        klog::line(_ReturnAddress(), "GATE",
            "title screen shown again: session ends, state %s -> MAIN_MENU",
            stateName(s_state));
        s_state = STATE_MAIN_MENU;
        resetSession();
    }
    orig_title_show(self, on);
}

// ------------------------------------------------------------------ install

int addOneHook(const char* name, void* target, void* detour, void** original)
{
    if (KenshiLib::AddHook(target, detour, original) == KenshiLib::SUCCESS)
        return 0;
    ErrorLog(std::string("KenshiIronMan gate: hook FAILED: ").append(name).c_str());
    return 1;
}

} // namespace

void onGameTick()
{
    // Deferred intro HUD message (delayed so the location banner does not
    // cover it). Retried every tick until the game world exists.
    if (s_introHudAt != 0 && GetTickCount() >= s_introHudAt)
    {
        GameWorld* gw = ou;
        if (gw != 0)
        {
            s_introHudAt = 0;
            s_lastHudTick = GetTickCount(); // bypass the throttle on purpose
            gw->showPlayerAMessage(
                std::string("Ironman: manual saves and loading are blocked for this run."), false);
        }
    }

    // ------------------------------------------------------------------
    // Step 5: periodic autosave timer (R3). Armed in enterSession() and by
    // the completing tick of the previous save. Fires only in an ironman
    // session (legacy sessions keep vanilla autosaves, D17/Q7). While the
    // game is paused the shot is simply deferred (the vanilla timer behaves
    // the same, pauseAutoSaveTimer 0x11C): the elapsed timer fires on the
    // first unpaused, idle tick.
    if (s_nextAutoSaveAt != 0 && s_state == STATE_IN_SESSION
        && !s_runId.empty() && !s_slotName.empty()
        && GetTickCount() >= s_nextAutoSaveAt && !s_saveAuthorized)
    {
        bool paused = false;
        GameWorld* gw = ou;
        if (gw != 0)
            paused = (gw->paused != 0);
        if (!paused && gui != 0)
            paused = gui->isPaused();

        SaveFileSystem* sfs = SaveFileSystem::getSingleton();
        const bool busy = sfs ? sfs->busy() : false;
        const bool saving = sfs ? (sfs->state == SaveFileSystem::SAVING) : false;

        SaveManager* sm = SaveManager::getSingleton();
        if (!paused && !busy && !saving && sm != 0)
        {
            // Disarm until the completing execute tick re-arms the timer:
            // s_saveAuthorized doubles as the "save in flight" semaphore.
            s_nextAutoSaveAt = 0;
            klog::line(0, "GATE", "periodic autosave fired (interval=%us)",
                (unsigned)(s_timerIntervalMs / 1000));
            // orig_save, NOT hook_save: the name is already the slot and we
            // authorize the save ourselves (the gate's save detour would
            // re-redirect and log it as an external autosave).
            orig_save(sm, s_slotName, true);
            s_saveAuthorized = true;
        }
    }

    if (!s_pendingFinalize)
        return;

    if (s_runId.empty() || s_slotName.empty())
    {
        klog::line(0, "GATE", "finalize skipped: no run identity (run=%d)", 0);
        s_pendingFinalize = false;
        return;
    }
    if (s_saveDir.empty())
    {
        klog::line(0, "GATE", "finalize skipped: saveGame never captured a target dir");
        s_pendingFinalize = false;
        return;
    }

    // The slot folder must exist and SaveFileSystem must be idle.
    const bool folderExists = (GetFileAttributesW(
        std::wstring(s_saveDir.begin(), s_saveDir.end()).c_str())
        != INVALID_FILE_ATTRIBUTES);

    SaveFileSystem* sfs = SaveFileSystem::getSingleton();
    const bool busy = sfs ? sfs->busy() : false;
    const bool saving = sfs ? (sfs->state == SaveFileSystem::SAVING) : false;

    if (!folderExists || busy || saving)
    {
        if (GetTickCount() - s_finalizeSince > c_finalizeTimeoutMs)
        {
            klog::line(0, "GATE",
                "finalize TIMEOUT after %u ms (folder=%d busy=%d saving=%d) - giving up",
                (unsigned)c_finalizeTimeoutMs, folderExists ? 1 : 0, busy ? 1 : 0,
                saving ? 1 : 0);
            s_pendingFinalize = false;
        }
        return;
    }

    // Idempotent: re-written after EVERY completed autosave (SaveFileSystem
    // may recreate the slot folder), and the registry line is refreshed too.
    if (ironman_passport::writeLock(s_saveDir, s_runId, s_slotName, s_createdUtc)
        && ironman_passport::registerRun(s_runId, s_slotName, s_createdUtc, "ALIVE"))
    {
        s_passportWritten = true;
        s_pendingFinalize = false;
        klog::line(0, "GATE",
            "passport written: lock=\"%s\\ironman.lock\" registry=\"%s\" run_id=%s",
            s_saveDir.c_str(), ironman_passport::registryPath().c_str(), s_runId.c_str());
    }
    else
    {
        klog::line(0, "GATE", "passport write FAILED (lock or registry) - retry next tick");
        s_finalizeSince = GetTickCount(); // keep trying within a fresh window
    }
}

// install(): public, declared in ironman_gate.h (still inside the
// ironman_gate namespace opened at the top of the file).

bool install()
{
    int failures = 0;

    failures += addOneHook("SaveManager::save",
        (void*)KenshiLib::GetRealAddress(&SaveManager::save), (void*)hook_save, (void**)&orig_save);
    failures += addOneHook("SaveManager::load(SaveInfo)",
        (void*)KenshiLib::GetRealAddress(static_cast<void (SaveManager::*)(const SaveInfo&, bool)>(&SaveManager::load)),
        (void*)hook_load_info, (void**)&orig_load_info);
    failures += addOneHook("SaveManager::load(string)",
        (void*)KenshiLib::GetRealAddress(static_cast<void (SaveManager::*)(const std::string&)>(&SaveManager::load)),
        (void*)hook_load_name, (void**)&orig_load_name);
    failures += addOneHook("SaveManager::saveGame",
        (void*)KenshiLib::GetRealAddress(&SaveManager::saveGame), (void*)hook_saveGame, (void**)&orig_saveGame);
    failures += addOneHook("SaveManager::newGame",
        (void*)KenshiLib::GetRealAddress(&SaveManager::newGame), (void*)hook_newGame, (void**)&orig_newGame);
    failures += addOneHook("SaveManager::import",
        (void*)KenshiLib::GetRealAddress(&SaveManager::import), (void*)hook_import, (void**)&orig_import);
    failures += addOneHook("SaveManager::execute",
        (void*)KenshiLib::GetRealAddress(&SaveManager::execute), (void*)hook_execute, (void**)&orig_execute);
    failures += addOneHook("SaveManager::showSave",
        (void*)KenshiLib::GetRealAddress(&SaveManager::showSave), (void*)hook_showSave, (void**)&orig_showSave);
    failures += addOneHook("SaveManager::showLoad",
        (void*)KenshiLib::GetRealAddress(&SaveManager::showLoad), (void*)hook_showLoad, (void**)&orig_showLoad);
    failures += addOneHook("SaveManager::showImport",
        (void*)KenshiLib::GetRealAddress(&SaveManager::showImport), (void*)hook_showImport, (void**)&orig_showImport);
    failures += addOneHook("TitleScreen::_NV_show",
        (void*)KenshiLib::GetRealAddress(&TitleScreen::_NV_show), (void*)hook_title_show, (void**)&orig_title_show);
    failures += addOneHook("SaveManager::updateAutoSave",
        (void*)KenshiLib::GetRealAddress(&SaveManager::updateAutoSave), (void*)hook_updateAutoSave, (void**)&orig_updateAutoSave);

    return failures == 0;
}

} // namespace ironman_gate

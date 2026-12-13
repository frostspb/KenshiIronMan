// gate_quit.cpp (Step 8.2 split out of ironman_gate.cpp): deferred
// Save & Quit state machine (PLAN Step 6) + quit-path hooks.
//
// 0.7.9 root cause summary (traces/step6_078_stack.txt; full history in
// docs/DEVLOG.md): the process runs RE_Kenshi\Kenshi_x64.exe ("Kenshi
// 1.0.65 - x64 (Newland)", PE TimeDateStamp 0x65D604D7, SizeOfImage
// 0x232C000) - NOT the game dir's kenshi_x64.exe; ForgottenGUI::shutDown
// runs from CRT atexit AFTER main() returned, so the save pipeline is
// already destroyed there and no save can follow it. Hence hook 18 =
// the confirmed-quit handler pause-menu onExitConfirmed(int) at raw RVA
// 0x913050 (verified in memory before hooking: PE identity + three byte
// signatures; a mismatch -> ErrorLog, Save & Quit disabled, vanilla quit).
//
// 0.7.10 (owner decision, 2026-12-12): the exit save runs with the game
// PAUSED (the vanilla pause-menu save state) - the world never runs
// unattended while the exit save is in flight.
//
// QuitPhase machine (driven from onQuitTick, the gate's world tick):
//   QUIT_NONE -> QUIT_ARMED   (confirmed quit consumed in the click hook)
//   QUIT_ARMED -> QUIT_SAVING (orig_save issued on the tick, still paused)
//   QUIT_SAVING -> QUIT_QUITTING (passport finalizer ran, or 45 s timeout)
//   QUIT_QUITTING -> QUIT_NONE (guarded re-issue of the original; the
//                               engine quits on its next frame callback)

#include "gate_quit.h"
#include "ironman_gate_internal.h" // shared gate state (s_state, orig_save, ...)
#include "klog.h"
#include "hook_install.h"

#include <intrin.h> // _ReturnAddress

#pragma warning(push)
#pragma warning(disable: 4100 4127 4482 4481 4512 4091 4005)
#include <Debug.h>          // DebugLog / ErrorLog (free functions)
#include <core/Functions.h> // KenshiLib::AddHook / GetRealAddress
#include <kenshi/Globals.h>
#include <kenshi/SaveManager.h>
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
#include <cstring> // memcmp (raw hook signature check)

namespace ironman_gate
{
namespace gate_quit
{

namespace
{

enum QuitPhase
{
    QUIT_NONE = 0,  // no deferred quit in flight
    QUIT_ARMED,     // confirmed quit consumed, waiting for the next world tick
    QUIT_SAVING,    // orig_save issued, waiting for the passport finalizer
    QUIT_QUITTING   // save settled (or timed out) - re-issue the original
};
QuitPhase s_quitPhase        = QUIT_NONE;
void*     s_quitSelf         = 0;             // panel object captured at the click
int       s_quitId           = 0;             // message box button id (2 = quit)
DWORD     s_quitSince        = 0;             // tick when QUIT_ARMED / QUIT_SAVING started
bool      s_quitFinalizeSeen = false;         // s_pendingFinalize went true once
bool      s_quitSettled      = false;         // the quit save completed (passport written)
// Must exceed c_finalizeTimeoutMs (30 s, gate): a first-ever save of a big
// base needs its passport BEFORE the engine quits, otherwise the slot
// would be a lock-less legacy save. The engine never abandons a write in
// flight itself.
const DWORD c_quitTimeoutMs = 45000;

// ---------------------------------------------------------------- 0.7.9
// Pinned raw address + byte signatures (target: RE_Kenshi\Kenshi_x64.exe
// only, see the file header). NOT SDK symbols.
const DWORD        k_quitConfirmRva     = 0x913050; // function start (.pdata 0x913050..0x9130E3)
//   cmp edx,2 ; jne ret ; sub rsp,68h
const unsigned char k_quitConfirmSig[]  = { 0x83,0xFA,0x02, 0x0F,0x85,0x88,0x00,0x00,0x00,
                                            0x48,0x83,0xEC,0x68 };
const DWORD        k_quitFlagRva        = 0x2132408; // engine quit flag (byte)
const DWORD        k_frameFlagTestRva   = 0x82AB58;  // Ogre frame callback: test of that flag
//   cmp byte ptr [rip+19078A9h],0   (rip target = 0x2132408)
const unsigned char k_frameFlagTestSig[] = { 0x80,0x3D,0xA9,0x78,0x90,0x01,0x00 };
const DWORD        k_frameCleanupRva    = 0x82AC16;  // ... mov dl,1 ; call cleanup(full=1)
const unsigned char k_frameCleanupSig[] = { 0xB2,0x01, 0xE8,0xE3,0xC3,0x81,0xFF };

// SEH wrappers (C2712-safe: no C++ objects inside). Another module's memory
// is read, a mismatch must never crash the game. 1 = match, 0 = mismatch,
// -1 = fault while reading.
int exeIdentityMatches(const unsigned char* base)
{
    int code = 0;
    __try
    {
        const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
        const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
        if (nt->FileHeader.TimeDateStamp == 0x65D604D7
            && nt->OptionalHeader.SizeOfImage == 0x232C000)
            code = 1;
    }
    __except (code = -1, EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return code;
}

int bytesMatch(const unsigned char* at, const unsigned char* expected, size_t size)
{
    int code = 0;
    __try
    {
        code = (memcmp(at, expected, size) == 0) ? 1 : 0;
    }
    __except (code = -1, EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return code;
}

// base + k_quitConfirmRva when the running exe is the analysed binary,
// otherwise 0 (ErrorLog says why; Save & Quit stays disabled and the game
// quits vanilla).
void* quitConfirmAddress()
{
    const unsigned char* base = (const unsigned char*)GetModuleHandleW(NULL);
    if (base == 0 || exeIdentityMatches(base) != 1)
    {
        ErrorLog("KenshiIronMan gate: Save & Quit DISABLED - unexpected Kenshi binary "
                 "(analysed: RE_Kenshi\\Kenshi_x64.exe, TimeDateStamp 0x65D604D7, "
                 "SizeOfImage 0x232C000).");
        return 0;
    }
    if (bytesMatch(base + k_quitConfirmRva, k_quitConfirmSig, sizeof(k_quitConfirmSig)) != 1
        || bytesMatch(base + k_frameFlagTestRva, k_frameFlagTestSig, sizeof(k_frameFlagTestSig)) != 1
        || bytesMatch(base + k_frameCleanupRva, k_frameCleanupSig, sizeof(k_frameCleanupSig)) != 1)
    {
        ErrorLog("KenshiIronMan gate: Save & Quit DISABLED - quit handler signature "
                 "mismatch (RVA 0x913050 / 0x82AB58 / 0x82AC16): another Kenshi build.");
        return 0;
    }
    return (void*)(base + k_quitConfirmRva);
}

// ---------------------------------------------------------------- hooks

// void onExitConfirmed(int id) (pause-menu quit confirmation): rcx = the
// panel object (unused by the original), edx = the message box button id.
// id 2 ("Yes") sets the engine quit flag and shows "Exiting...."; every
// other id returns immediately (vanilla no-op).
typedef void (*QuitConfirmFn)(void* self, int id);
QuitConfirmFn orig_titleExitConfirmed = 0;

void hook_titleExitConfirmed(void* self, int id)
{
    if (id != 2)
    {
        orig_titleExitConfirmed(self, id); // other buttons: vanilla no-op
        return;
    }
    klog::line(_ReturnAddress(), "GATE QUIT",
        "quit confirmed (id=%d) this=%p state=%s run=%d phase=%d",
        id, self, stateName(s_state), s_runId.empty() ? 0 : 1, (int)s_quitPhase);
    if (s_state != STATE_IN_SESSION || s_runId.empty() || !rosterReady())
    {
        // Nothing to save: main menu, legacy session, or character creation
        // (the roster is still empty - scenario F) -> vanilla quit.
        if (s_state == STATE_IN_SESSION && !s_runId.empty())
            klog::line(_ReturnAddress(), "GATE QUIT",
                "quit passed through: no roster yet (character creation) - no save");
        orig_titleExitConfirmed(self, id);
        return;
    }
    if (s_quitPhase != QUIT_NONE)
    {
        // A second confirmation while Save & Quit is in flight. Consumed:
        // the engine quit would tear the save pipeline down mid-write.
        klog::line(_ReturnAddress(), "GATE QUIT",
            "quit confirmation while Save & Quit is in flight (phase=%d) - ignored",
            (int)s_quitPhase);
        return;
    }
    s_quitSelf = self;
    s_quitId = id;
    s_quitSince = GetTickCount();
    s_quitFinalizeSeen = false;
    s_quitSettled = false;
    s_quitPhase = QUIT_ARMED; // consumed: g_quit stays 0, the save runs on the tick
    klog::line(_ReturnAddress(), "GATE QUIT",
        "quit CONFIRMED and consumed - Save & Quit armed (save on the next world tick)");
}

// ForgottenGUI::shutDown: log-only (the save lives on the world tick via
// the QuitPhase machine). Warns when an unsaved run reaches it through a
// path without a confirmation (Alt-F4 / Esc on the title screen set the
// same engine flag without Save & Quit): main() has already returned and
// SaveFileSystem::cleanup(full=1) has already run - saving is impossible.
void (*orig_guiShutDown)(ForgottenGUI*);
void hook_guiShutDown(ForgottenGUI* self)
{
    klog::line(_ReturnAddress(), "GATE QUIT",
        "ForgottenGUI::shutDown this=%p state=%s run=%d phase=%d",
        (void*)self, stateName(s_state), s_runId.empty() ? 0 : 1,
        (int)s_quitPhase);
    if (s_state == STATE_IN_SESSION && !s_runId.empty() && s_quitPhase == QUIT_NONE
        && !s_quitSettled)
    {
        s_nextAutoSaveAt = 0;
        klog::line(_ReturnAddress(), "GATE QUIT",
            "shutDown with an unsaved run and no quit confirmation seen (Alt-F4?): "
            "Save & Quit skipped - the engine itself saves nothing on exit");
    }
    orig_guiShutDown(self);
}

// Plain workers (C2712-safe): re-issue the consumed confirmation (the
// original sets the engine quit flag + HUD "Exiting...."; the engine quits
// on its next frame callback) and, if that ever faults, the flag alone.
void fireQuitWorker()
{
    if (orig_titleExitConfirmed != 0)
        orig_titleExitConfirmed(s_quitSelf, s_quitId);
}

int guardedFireQuit()
{
    int code = 0;
    __try
    {
        fireQuitWorker();
    }
    __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return code;
}

int guardedSetQuitFlag()
{
    int code = 0;
    __try
    {
        unsigned char* flag = (unsigned char*)GetModuleHandleW(NULL) + k_quitFlagRva;
        *flag = 1;
    }
    __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return code;
}

} // namespace

void onSessionStart()
{
    s_quitSettled = false; // no Save & Quit completed in this session yet
}

bool onQuitTick()
{
    // Runs FIRST (see gate_quit.h): while a quit is in flight no other tick
    // business (intro HUD / periodic timer) may interfere.
    if (s_quitPhase == QUIT_ARMED)
    {
        if (s_state == STATE_DEAD)
        {
            // 7.1b.4 race: the squad died while the quit was armed - skip
            // the exit save (a dead run never writes) and quit as-is.
            klog::line(0, "GATE QUIT",
                "Save & Quit: run is DEAD - skipping the exit save");
            s_quitPhase = QUIT_QUITTING;
        }
        else
        {
            s_nextAutoSaveAt = 0; // the periodic timer is moot now
            SaveManager* sm = SaveManager::getSingleton();
            if (sm != 0 && !s_slotName.empty())
            {
                ensureRunSlotNamed(0); // Step 6.2 (before the first saveGame)
                // 0.7.10: no unpause - the save runs in the engine's
                // pause-menu save state, the world stays frozen during the
                // exit save. Player feedback: the game is saving, then exits.
                s_lastHudTick = GetTickCount() - c_hudThrottleMs; // bypass the throttle
                hud("Ironman: saving before quit...");
                if (!s_saveAuthorized) // reuse a periodic autosave in flight
                {
                    orig_save(sm, s_slotName, true);
                    s_saveAuthorized = true;
                }
                s_quitSince = GetTickCount();
                s_quitPhase = QUIT_SAVING;
                klog::line(0, "GATE QUIT",
                    "Save & Quit: save issued on the world tick (slot \"%s\") - "
                    "the engine tick execute will perform it",
                    s_slotName.c_str());
            }
            else
            {
                klog::line(0, "GATE QUIT",
                    "Save & Quit: SaveManager unavailable - quitting without a save");
                s_quitPhase = QUIT_QUITTING;
            }
        }
    }
    else if (s_quitPhase == QUIT_SAVING)
    {
        if (s_pendingFinalize)
            s_quitFinalizeSeen = true;
        // Settled = the passport finalizer ran to completion (it cleared
        // s_pendingFinalize again). Timeout = give up and quit anyway.
        const bool settled = (s_quitFinalizeSeen && !s_pendingFinalize);
        if (settled || GetTickCount() - s_quitSince > c_quitTimeoutMs)
        {
            s_quitSettled = settled;
            klog::line(0, "GATE QUIT",
                "Save & Quit: save settled%s (passport=%d) - quitting",
                settled ? "" : " by TIMEOUT", s_passportWritten ? 1 : 0);
            s_quitPhase = QUIT_QUITTING;
        }
    }

    if (s_quitPhase == QUIT_QUITTING)
    {
        // 0.7.9: re-issue the consumed confirmation. The phase is reset
        // FIRST (nothing may re-enter the machine), and no other tick
        // business follows: the original sets the engine quit flag and the
        // engine quits on its next frame callback - exactly like vanilla.
        s_quitPhase = QUIT_NONE;
        s_saveAuthorized = false;
        s_nextAutoSaveAt = 0;
        klog::line(0, "GATE QUIT",
            "Save & Quit: re-issuing the quit confirmation (settled=%d passport=%d)",
            s_quitSettled ? 1 : 0, s_passportWritten ? 1 : 0);
        const int fault = guardedFireQuit();
        if (fault != 0)
        {
            // The original only writes a byte and shows a HUD message; if
            // even that faulted, set the engine flag ourselves (same byte,
            // verified by k_frameFlagTestSig).
            const int flagFault = guardedSetQuitFlag();
            klog::line(0, "GATE QUIT",
                "quit re-issue FAULT 0x%x - engine quit flag set directly (fault 0x%x)",
                fault, flagFault);
        }
        return true; // the tick is consumed
    }
    return false;
}

bool installQuitHooks()
{
    int failures = 0;

    failures += hook_install::add("gate", "ForgottenGUI::shutDown",
        (void*)KenshiLib::GetRealAddress(&ForgottenGUI::shutDown), (void*)hook_guiShutDown,
        (void**)&orig_guiShutDown);
    // 0.7.9: hook 18 = the confirmed-quit handler, raw address (not an SDK
    // symbol) in the binary the RE_Kenshi loader runs. Verified in memory
    // first: a mismatch is an ErrorLog and Save & Quit stays disabled (the
    // other hooks are unaffected; counted as a failure so the log shows it).
    void* quitConfirm = quitConfirmAddress();
    if (quitConfirm != 0)
        failures += hook_install::add("gate", "pause-menu onExitConfirmed(int) [raw RVA 0x913050]",
            quitConfirm, (void*)hook_titleExitConfirmed, (void**)&orig_titleExitConfirmed);
    else
        ++failures;

    return failures == 0;
}

} // namespace gate_quit
} // namespace ironman_gate

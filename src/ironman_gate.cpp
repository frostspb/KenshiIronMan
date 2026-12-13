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
// 18 permanent hooks (one detour per address, D14): the 12 through Step 5
// (SaveManager: save, load x2, saveGame, newGame, import, execute, showSave,
// showLoad, showImport, updateAutoSave + TitleScreen::_NV_show) plus the
// Step 6 exit hooks TitleScreen::exitGame, ForgottenGUI::restart (6.1a
// discovery), ForgottenGUI::shutDown (log-only since 0.7.7), the 0.7.6
// teardown-order diagnostics ForgottenGUI::clearGUI + SaveFileSystem::cleanup,
// and the 0.7.9 raw-address hook of the confirmed-quit handler
// pause-menu onExitConfirmed (RVA 0x913050 in RE_Kenshi\Kenshi_x64.exe,
// verified in memory before hooking - see the 0.7.9 block below).
// 0.7.8: every quit-path hook dumps the captured stack (logQuitStack).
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
#include <kenshi/PlayerInterface.h>
#include <kenshi/Character.h>
#include <kenshi/gui/TitleScreen.h>
#include <kenshi/gui/ForgottenGUI.h>
#include <kenshi/gui/MainBarGUI.h>
#include <mygui/MyGUI_Gui.h>
#include <mygui/MyGUI_Window.h>
#include <mygui/MyGUI_TextBox.h>
#include <mygui/MyGUI_Button.h>
#include <mygui/MyGUI_Delegate.h>
#include <mygui/MyGUI_InputManager.h>
#include <mygui/MyGUI_Widget.h>
#pragma warning(pop)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <string>
#include <vector>
#include <cstring> // memcmp (raw hook signature check)

namespace ironman_gate {

namespace {

// ------------------------------------------------------------------ state

enum GateState
{
    STATE_MAIN_MENU = 0,
    STATE_LOADING,
    STATE_IN_SESSION,
    // Step 7 (0.8.0): death confirmed by the sensor. The player stays in the
    // world watching (canonical Kenshi permadeath, owner 2026-12-13) - only
    // ALL saving is blocked and the run is DEAD in the registry.
    STATE_DEAD
};

const char* stateName(GateState s)
{
    switch (s)
    {
    case STATE_MAIN_MENU:  return "MAIN_MENU";
    case STATE_LOADING:    return "LOADING";
    case STATE_IN_SESSION: return "IN_SESSION";
    case STATE_DEAD:       return "DEAD";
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
// Step 6.2: false for a fresh run until the slot name has been fixed from
// the squad leader's name (the startNewRun value is a timestamp placeholder).
// Resumed runs (lock adoption) are final from the start.
bool        s_slotFinal = true;

// Save authorization (Q3): set only by our detour of SaveManager::save when
// it forwards an autosave; cleared on the tick that completes the save.
bool s_saveAuthorized = false;

// Passport finalization (set when a run-slot autosave completed).
bool  s_pendingFinalize = false;
DWORD s_finalizeSince   = 0;

// Step 7.1b (0.8.1): deferred slot quarantine. enterDead() only ARMS it;
// the rename itself runs from the tick once SaveFileSystem is idle. Reason
// (traces/step7_080_dead.txt): the periodic autosave was still being written
// when the death was confirmed (+68.813 s; the finalizer saw an idle
// SaveFileSystem only at +68.844 s) - a rename issued right there races the
// worker (its open handles -> ERROR_ACCESS_DENIED, or a half-written corpse).
// The target is captured per run, so leaving the dead session (New Game)
// neither loses nor misdirects a still-pending quarantine.
bool        s_pendingQuarantine = false;
std::string s_quarantineDir;    // slot folder of the dead run
std::string s_quarantineRunId;  // run_id of the dead run (R7 re-check)
DWORD       s_quarantineSince = 0;

// Step 6.1b (0.7.9): the deferred Save & Quit state machine. The 0.7.7/0.7.8
// theory "shutDown is called from a MyGUI click dispatch by an unnamed
// callback at 0x6EAA2C" was wrong on both counts: the stacks of
// traces/step6_078_stack.txt show main() RETURNING first - shutDown runs
// from CRT atexit (MSVCR100 -> handler 0x6EAA00 -> shutDown -> clearGUI) -
// and the "mid-instruction" findings came from analysing the wrong file:
// the process does not run the game dir's kenshi_x64.exe (1.0.68) but the
// loader's RE_Kenshi\Kenshi_x64.exe ("Kenshi 1.0.65 - x64 (Newland)"), the
// binary the RE_Kenshi RVA table Steam_1.0.65.br describes. Chain there:
//   Esc menu "Quit" -> pause-menu confirmExit (0x913730): messageBox
//     "Are you sure you want to exit?" (btn set 6, modal, callback)
//   -> "Yes" = id 2 -> pause-menu onExitConfirmed(int) (0x913050):
//     g_quit = 1 (byte 0x2132408), HUD "Exiting...."
//   -> next Ogre frame callback (0x82AAF0): g_quit set -> (waits while
//     SaveFileSystem::state > 0) world teardown, cleanup(full=1) at
//     0x82AC18, return false -> Ogre loop ends -> main() returns -> exit.
// Hook 18 = onExitConfirmed: with an active run the CONFIRMED quit is
// consumed (g_quit stays 0, the exit chain never starts), the machine
// issues the run save on the next world tick (STILL PAUSED, 0.7.10),
// waits for the
// passport finalizer, then re-issues the original (g_quit = 1) - the engine
// quits on its next frame exactly like vanilla, with its own "wait for an
// in-flight save" guard still in place.
enum QuitPhase
{
    QUIT_NONE = 0,  // no deferred quit in flight
    QUIT_ARMED,     // confirmed quit consumed, waiting for the next world tick
    QUIT_SAVING,    // orig_save issued, waiting for the passport finalizer
    QUIT_QUITTING   // save settled (or timed out) - re-issue the original
};
QuitPhase      s_quitPhase = QUIT_NONE;
void*          s_quitSelf = 0;            // panel object captured at the click
int            s_quitId   = 0;            // message box button id (2 = quit)
DWORD          s_quitSince = 0;           // tick when QUIT_ARMED / QUIT_SAVING started
bool           s_quitFinalizeSeen = false; // s_pendingFinalize went true once
bool           s_quitSettled = false;     // the quit save completed (passport written)
// Must exceed c_finalizeTimeoutMs (30 s): a first-ever save of a big base
// needs its passport BEFORE the engine quits, otherwise the slot would be a
// lock-less legacy save. The engine itself never abandons a write in flight.
const DWORD    c_quitTimeoutMs = 45000;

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

// True once the player roster has its first row (character creation done).
// Pointer reads only: safe inside a MyGUI event dispatch.
bool rosterReady()
{
    GameWorld* gw = ou;
    PlayerInterface* player = (gw != 0) ? gw->player : 0;
    return player != 0
        && player->playerCharacters.valid()
        && player->playerCharacters.size() > 0;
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

// ------------------------------------------------------------------ Step 6 helpers

// Step 6.2: readable slot name from the squad leader. The placeholder from
// startNewRun (Ironman-YYYYMMDD-HHMMSS) stays until the roster gains its
// first row; the final name is fixed BEFORE the first saveGame of the run,
// so no folder rename is ever needed (approved design 2026-12-12). The final
// name is PURE ASCII (see 6.2b below); if nothing usable is left, the
// timestamp placeholder stays.
// Transliteration table for Cyrillic -> Latin (Step 6.2b): indices 0..31 =
// U+0410..U+043F style upper А..Я, 32..63 = lower а..я; Ё/ё handled inline
// (U+0401/0451). Hard sign (Ъ/ъ) and soft sign (Ь/ь) map to "" (dropped).
const char* const k_cyrillicLatin[64] = {
    "A",  "B",  "V",  "G",  "D",  "E",  "Zh", "Z",  "I",  "Y",  "K",  "L",
    "M",  "N",  "O",  "P",  "R",  "S",  "T",  "U",  "F",  "H",  "Ts", "Ch",
    "Sh", "Sch", "",   "Y",  "",   "E",  "Yu", "Ya",
    "a",  "b",  "v",  "g",  "d",  "e",  "zh", "z",  "i",  "y",  "k",  "l",
    "m",  "n",  "o",  "p",  "r",  "s",  "t",  "u",  "f",  "h",  "ts", "ch",
    "sh", "sch", "",   "y",  "",   "e",  "yu", "ya"
};

void ensureRunSlotNamed(void* caller)
{
    if (s_slotFinal || s_runId.empty() || s_slotName.empty())
        return;
    GameWorld* gw = ou;
    PlayerInterface* player = (gw != 0) ? gw->player : 0;
    if (player == 0)
        return;
    const lektor<Character*>& roster = player->playerCharacters; // 0x2B0
    if (!roster.valid() || roster.size() == 0)
        return;
    Character* const* chars = roster.begin();
    if (chars == 0 || chars[0] == 0)
        return;
    Character* leader = chars[0];

    // Step 6.2b (2026-12-12, traces/step6_cyrillic_fail.txt): CP_ACP slot
    // names are rejected by the engine's save path (the game shows "could
    // not save the game" and SaveFileSystem hangs on exit). The slot name
    // must be pure ASCII: Cyrillic code points are transliterated to Latin
    // (Vasya-style, official-ish passport-less scheme), everything else
    // passes the [A-Za-z0-9_-] filter, and an empty result falls back to
    // the timestamp placeholder that startNewRun() already put in s_slotName.
    const std::string& raw = leader->displayName;

    // 1) UTF-8 -> UTF-16, strict (MB_ERR_INVALID_CHARS): a bad sequence
    //    fails the whole conversion -> placeholder, never a half-decode.
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        raw.data(), (int)raw.size(), NULL, 0);
    std::string ascii;
    if (wlen > 0)
    {
        std::vector<wchar_t> wide((size_t)wlen);
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            raw.data(), (int)raw.size(), &wide[0], wlen);

        // 2) Code point -> Latin. Case follows the input ("Вася" -> "Vasya").
        for (int i = 0; i < wlen && ascii.size() < 24; ++i)
        {
            const wchar_t c = wide[i];
            const char* t = 0;
            if ((c >= 0x0410 && c <= 0x044F))     // А..я (no Ё)
                t = k_cyrillicLatin[c >= 0x0430 ? c - 0x0430 + 32
                                                : c - 0x0410];
            else if (c == 0x0401) t = "Yo";       // Ё
            else if (c == 0x0451) t = "yo";       // ё
            if (t != 0)
            {
                for (const char* p = t; *p != '\0' && ascii.size() < 24; ++p)
                    ascii.push_back(*p);
                continue;
            }
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
                || (c >= '0' && c <= '9') || c == '_' || c == '-')
                ascii.push_back((char)c);
            else if (c == ' ')
                ascii.push_back('_'); // keep word separation readable
            // everything else (other scripts, punctuation) is dropped
        }
    }

    if (!ascii.empty())
    {
        s_slotName = "Ironman-" + ascii;
        s_slotFinal = true;
        klog::line(caller, "GATE",
            "slot name fixed from the squad leader: \"%s\"", s_slotName.c_str());
    }
    else
    {
        // Empty / invalid UTF-8 / nothing left after the filter: the
        // timestamp placeholder (Ironman-YYYYMMDD-HHMMSS) is already in
        // s_slotName - just fix it so this never runs again for the run.
        s_slotFinal = true;
        klog::line(caller, "GATE",
            "slot name NOT representable in ASCII - placeholder kept: \"%s\"",
            s_slotName.c_str());
    }
}

// Step 6.5 (0.7.2): custom modal box. The engine's ForgottenGUI::messageBox
// turned out to be a DEBUG STUB (owner test 2026-12-12, traces
// step6_msgbox_click_crash / step6_fix_verify): btn=0 draws a raw [0,0]
// window with three A/B/C buttons, the click crashes, and our SEH probe
// logged FAULT 0xc0000005. We build our own MyGUI window instead (the
// KillButton example pattern): Kenshi_WindowCX + Kenshi_TextboxPaintedText
// + Kenshi_Button1 on layer "Window", centered, modal via
// InputManager::addWidgetModal. The 0.7.1 deferral lesson stays: widgets
// are created/destroyed ONLY on the idle execute tick, never inside a MyGUI
// event callback - the OK click just sets a flag.
bool s_pendingBox = false;
std::string s_pendingBoxText;
MyGUI::Window* s_boxWindow = 0;   // live box (0 = none)
bool s_boxDestroyPending = false; // set by the OK click, honored on the next idle tick

void onBoxOkClick(MyGUI::Widget* sender)
{
    (void)sender; // never destroy widgets inside the click dispatch
    s_boxDestroyPending = true;
}

// Plain workers doing the actual MyGUI work (no SEH here, so C++ objects
// may live inside); the guarded* wrappers below call them under SEH.

bool createBoxWindow(const std::string& message)
{
    MyGUI::Gui* g = MyGUI::Gui::getInstancePtr();
    if (g == 0)
        return false;
    s_boxWindow = g->createWidgetReal<MyGUI::Window>("Kenshi_WindowCX",
        0.32f, 0.34f, 0.36f, 0.26f, MyGUI::Align::Center, "Window",
        "IronmanBox");
    if (s_boxWindow == 0)
        return false;
    s_boxWindow->setCaption("Ironman");
    MyGUI::TextBox* body = s_boxWindow->getClientWidget()
        ->createWidgetReal<MyGUI::TextBox>("Kenshi_TextboxPaintedText",
            0.05f, 0.05f, 0.9f, 0.62f, MyGUI::Align::Center, "IronmanBody");
    if (body != 0)
        body->setCaptionWithReplacing(message);
    MyGUI::Button* ok = s_boxWindow->getClientWidget()
        ->createWidgetReal<MyGUI::Button>("Kenshi_Button1",
            0.35f, 0.72f, 0.3f, 0.22f, MyGUI::Align::Center, "IronmanOk");
    if (ok != 0)
    {
        ok->setCaption("OK");
        ok->eventMouseButtonClick += MyGUI::newDelegate(onBoxOkClick);
    }
    MyGUI::InputManager* im = MyGUI::InputManager::getInstancePtr();
    if (im != 0)
        im->addWidgetModal(s_boxWindow);
    return true;
}

void destroyBoxWindow()
{
    if (s_boxWindow == 0)
        return;
    MyGUI::InputManager* im = MyGUI::InputManager::getInstancePtr();
    if (im != 0)
        im->removeWidgetModal(s_boxWindow);
    MyGUI::Gui* g = MyGUI::Gui::getInstancePtr();
    if (g != 0)
        g->destroyWidget(s_boxWindow);
    s_boxWindow = 0;
}

// SEH wrappers (no locals with destructors inside, C2712-safe): a fault in
// the MyGUI calls becomes a GATE log line instead of a crash.
int guardedCreateBox(const std::string& message)
{
    int code = 0;
    __try
    {
        if (!createBoxWindow(message))
            code = 1; // MyGUI::Gui singleton missing
    }
    __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return code;
}

int guardedDestroyBox()
{
    int code = 0;
    __try
    {
        destroyBoxWindow();
    }
    __except (code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return code;
}

// Called from the idle execute tick (deferred UI, 0.7.1 lesson).
void showPendingMenuBox(void* caller)
{
    if (s_boxDestroyPending)
    {
        s_boxDestroyPending = false;
        const int fault = guardedDestroyBox();
        if (fault != 0)
            klog::line(caller, "GATE", "menu box destroy FAULT 0x%x", fault);
        else
            klog::line(caller, "GATE", "menu box closed by the player");
    }
    if (s_boxWindow != 0)
        return; // a box is already open; the pending text waits
    if (!s_pendingBox || s_pendingBoxText.empty())
        return;
    s_pendingBox = false;
    const std::string message(s_pendingBoxText);
    s_pendingBoxText.clear();
    const int code = guardedCreateBox(message);
    if (code == 0)
        klog::line(caller, "GATE", "menu box shown: \"%s\"", message.c_str());
    else if (code == 1)
        klog::line(caller, "GATE", "menu box skipped: MyGUI::Gui singleton missing");
    else
        klog::line(caller, "GATE",
            "menu box create FAULT 0x%x (skin name rejected?); text was: \"%s\"",
            code, message.c_str());
}

void menuMessageBox(const char* message)
{
    if (message == 0 || message[0] == '\0')
        return;
    s_pendingBoxText = message;
    s_pendingBox = true;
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
    LOAD_BLOCK_TAMPERED,    // no lock, but a registry line exists for the slot
    LOAD_BLOCK_REGISTRY     // valid lock, but no valid registry line (Step 6.3
                            // desync: registry deleted/replaced/edited)
};

const char* verdictName(LoadVerdict v)
{
    switch (v)
    {
    case LOAD_ALLOW_RUN:     return "ALLOW_RUN";
    case LOAD_ALLOW_LEGACY:  return "ALLOW_LEGACY";
    case LOAD_BLOCK_DEAD:    return "BLOCK_DEAD";
    case LOAD_BLOCK_TAMPERED: return "BLOCK_TAMPERED";
    case LOAD_BLOCK_REGISTRY: return "BLOCK_REGISTRY";
    default:                 return "?";
    }
}

// Lock must be pre-read by the caller (slot folder = location or
// userSavePath + name). Lock valid + DEAD -> blocked; lock valid + ALIVE ->
// allowed; lock valid + NOT_FOUND -> blocked (Step 6.3 desync: a run whose
// lock exists WAS registered, so a missing/invalid registry line means the
// registry was deleted or edited by hand); lock missing + registry line for
// the slot -> tampered (hand-deleted lock) -> blocked; neither -> legacy.
LoadVerdict judgeMenuLoad(const ironman_passport::LockData& lock,
                          const std::string& slot)
{
    if (lock.valid)
    {
        const ironman_passport::RunStatus st =
            ironman_passport::runStatusByRunId(lock.runId);
        if (st == ironman_passport::RUN_DEAD)
            return LOAD_BLOCK_DEAD;
        if (st == ironman_passport::RUN_NOT_FOUND)
            return LOAD_BLOCK_REGISTRY;
        return LOAD_ALLOW_RUN; // ALIVE
    }
    if (ironman_passport::runStatusBySlot(slot) != ironman_passport::RUN_NOT_FOUND)
        return LOAD_BLOCK_TAMPERED;
    // 2026-12-12 fix (owner test 0.7.2): the registry line may exist but be
    // checksum-dead (salt regenerated after the line was written, hand edit,
    // pre-6.3 format) - runStatusBySlot reads those as NOT_FOUND. A slot the
    // registry remembers in ANY form is still known: a missing lock must not
    // launder it into a legacy save (BLOCK_TAMPERED either way).
    if (ironman_passport::slotRegistered(slot))
        return LOAD_BLOCK_TAMPERED;
    return LOAD_ALLOW_LEGACY;
}

bool verdictBlocks(LoadVerdict v)
{
    return v == LOAD_BLOCK_DEAD || v == LOAD_BLOCK_TAMPERED
        || v == LOAD_BLOCK_REGISTRY;
}

// verdict-specific reason text for the GATE BLOCK lines.
const char* verdictReason(LoadVerdict v)
{
    switch (v)
    {
    case LOAD_BLOCK_DEAD:      return "run is DEAD in the registry";
    case LOAD_BLOCK_TAMPERED: return "ironman.lock missing while its registry line still exists";
    case LOAD_BLOCK_REGISTRY:  return "no valid registry record for a locked run (registry deleted/edited)";
    default:                   return "";
    }
}

// Step 6.5: player-facing text for the blocked verdicts.
const char* verdictBoxText(LoadVerdict v)
{
    switch (v)
    {
    case LOAD_BLOCK_DEAD:
        return "This Ironman run is dead and cannot be loaded.";
    case LOAD_BLOCK_TAMPERED:
        return "ironman.lock is missing from this save (deleted by hand). Load blocked.";
    case LOAD_BLOCK_REGISTRY:
        return "No valid Ironman registry record for this run (registry deleted or edited). Load blocked.";
    default:
        return "";
    }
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
        menuMessageBox(verdictBoxText(verdict)); // Step 6.5
        return false;
    }
    if (lock.valid)
    {
        // An ironman run: hand over its RunID. The slot name is final (it
        // is the folder the lock was read from).
        s_runId = lock.runId;
        s_slotName = slot;
        s_slotFinal = true;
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
        s_slotFinal = true;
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

// One GATE decision line per menu-load check + the Step 6.5 messageBox on
// a blocked verdict.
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
        menuMessageBox(verdictBoxText(v)); // Step 6.5
        return false;
    }
    klog::line(caller, "GATE", "menu load via %s slot=\"%s\" verdict=%s",
        via, slot.c_str(), verdictName(v));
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
    // Step 6.2: timestamp PLACEHOLDER - replaced by "Ironman-<leader name>"
    // at the first save (ensureRunSlotNamed), before any saveGame happens.
    s_slotName = ironman_passport::makeSlotName();
    s_slotFinal = false;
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
    s_quitSettled = false; // no Save & Quit completed in this session yet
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
    s_slotFinal = true;
    s_createdUtc.clear();
    s_passportWritten = false;
    s_saveAuthorized = false;
    s_pendingFinalize = false;
    s_introHudAt = 0;
    s_saveDir.clear();
    resetAutoSaveContext();
    death_sensor::reset();
}

// ------------------------------------------------------------------ Step 7

// 7.2 (R7): 0.8.1-permadeath - REAL quarantine (owner confirmation
// 2026-12-13, after the dry-run PASS in traces/step7_080_dead.txt). The
// config-file switch for it arrives in Step 8.
const bool c_quarantineDryRun = false;

// 7.1: IN_SESSION -> DEAD. The death sensor has confirmed living == 0 (its
// own 3-poll debounce already guards against the 0.3.1 false positives).
// Actions in order (PLAN 7.1): registry DEAD -> slot quarantine (R7: only
// with this session's valid lock) -> all saving blocked from now on -> the
// 7.1c modal box. NO kick to the main menu (owner 2026-12-13): the camera
// stays in the world - canonical Kenshi permadeath, the player exits when
// they have watched enough.
void enterDead(void* caller)
{
    s_state = STATE_DEAD;
    s_nextAutoSaveAt = 0; // 7.1b.4: no further autosaves while dead
    s_introHudAt = 0;
    klog::line(caller, "GATE PERMADEATH",
        "death confirmed by the sensor: state IN_SESSION -> DEAD (run_id=%s)",
        s_runId.c_str());

    // 1) Registry: mark the run DEAD (atomic upsert, re-reads on load).
    const bool marked =
        ironman_passport::registerRun(s_runId, s_slotName, s_createdUtc, "DEAD");
    klog::line(caller, "GATE PERMADEATH",
        "registry mark DEAD %s (run_id=%s slot=\"%s\")",
        marked ? "written" : "FAILED", s_runId.c_str(), s_slotName.c_str());

    // 2) Slot quarantine (R7 validated). s_saveDir is the real on-disk
    // target captured by the saveGame hook; empty = the run died before its
    // first save (nothing on disk to quarantine). 0.8.1: only ARMED here -
    // runPendingQuarantine() (below) renames once SaveFileSystem is idle,
    // because the death confirmation can land inside an in-flight save.
    if (!s_saveDir.empty())
    {
        s_quarantineDir     = s_saveDir;
        s_quarantineRunId   = s_runId;
        s_quarantineSince   = GetTickCount();
        s_pendingQuarantine = true;
        klog::line(caller, "GATE PERMADEATH",
            "slot quarantine armed (dry_run=%d folder=\"%s\") - renames when "
            "SaveFileSystem is idle",
            c_quarantineDryRun ? 1 : 0, s_saveDir.c_str());
    }
    else
    {
        klog::line(caller, "GATE PERMADEATH",
            "slot quarantine skipped: no save dir captured (died before the first save)");
    }

    // 3) 7.1c: the modal box (own MyGUI window, deferred to the idle execute
    // tick by menuMessageBox). HUD echo for the log side.
    hud("Ironman: the run is over - all saving is blocked.");
    menuMessageBox(
        "Your squad has fallen. This Ironman run is over and cannot be "
        "loaded again.\nYou may keep watching the world; quit through the "
        "menu when you are ready.");
}

// 0.8.1: performs the quarantine armed by enterDead(). Called from the tick;
// while SaveFileSystem reports a save in flight it simply comes back on the
// next tick (the engine never abandons a write in flight). Bounded by
// c_finalizeTimeoutMs so a stuck worker cannot pin the rename forever.
// NOT cleared by resetSession(): a New Game started from the dead session
// must not lose a quarantine that is still waiting for the idle worker.
void runPendingQuarantine()
{
    if (!s_pendingQuarantine)
        return;

    SaveFileSystem* sfs = SaveFileSystem::getSingleton();
    const bool busy   = sfs ? sfs->busy() : false;
    const bool saving = sfs ? (sfs->state == SaveFileSystem::SAVING) : false;
    if (busy || saving)
    {
        if (GetTickCount() - s_quarantineSince > c_finalizeTimeoutMs)
        {
            klog::line(0, "GATE PERMADEATH",
                "slot quarantine TIMEOUT after %u ms (SaveFileSystem busy=%d "
                "saving=%d) - giving up, slot stays un-renamed (registry DEAD "
                "still blocks the load)",
                (unsigned)c_finalizeTimeoutMs, busy ? 1 : 0, saving ? 1 : 0);
            s_pendingQuarantine = false;
        }
        return;
    }
    s_pendingQuarantine = false;

    std::string target;
    unsigned long lastError = 0;
    const int q = ironman_passport::quarantineSlotFolder(
        s_quarantineDir, s_quarantineRunId, c_quarantineDryRun, &target,
        &lastError);
    klog::line(0, "GATE PERMADEATH",
        "slot quarantine: %s (dry_run=%d folder=\"%s\" target=\"%s\")",
        q == 0 ? "RENAMED" :
        q == 1 ? "dry-run: folder would be quarantined" :
        q == 2 ? "no folder on disk" :
        q == 3 ? "REFUSED: lock missing/invalid/foreign" :
        q == 4 ? "SKIPPED: no free _dead_<slot> name" :
                 "FAILED (rename error)",
        c_quarantineDryRun ? 1 : 0, s_quarantineDir.c_str(), target.c_str());
    if (q == -1)
        klog::line(0, "GATE PERMADEATH",
            "slot quarantine: MoveFileExW failed - GetLastError=%lu",
            (unsigned long)lastError);

    // The pending passport write of the in-flight save belongs to the dead
    // run: the finalizer would only skip it (its STATE_DEAD branch), and
    // after the rename its folderExists probe would miss and report a
    // misleading TIMEOUT 30 s later. SaveFileSystem is idle here, so the
    // Save & Quit "settled" semantics (finalizer ran after the worker) hold.
    if (q == 0 && s_pendingFinalize && s_state == STATE_DEAD)
    {
        s_pendingFinalize = false;
        klog::line(0, "GATE",
            "finalize skipped: run is DEAD (lock untouched, status stays DEAD)");
    }
}

// ------------------------------------------------------------------ hooks

// SaveManager::save(const std::string&, bool autosave)
void (*orig_save)(SaveManager*, const std::string&, bool);
void hook_save(SaveManager* self, const std::string& name, bool autosave)
{
#if KENSHI_IRONMAN_TRACER
    TRACER_LOG("SaveManager::save", "name=\"%s\" autosave=%d", name.c_str(), autosave ? 1 : 0);
#endif
    if (s_state == STATE_DEAD && !s_runId.empty())
    {
        // Step 7.1b.4: a dead run never writes again - the slot must not be
        // recreated by a late vanilla/RE_Kenshi autosave on the way out.
        klog::line(_ReturnAddress(), "GATE BLOCK",
            "save(name=\"%s\") blocked: run is DEAD", name.c_str());
        hud("Ironman: the run is over - all saving is blocked.");
        return; // original NOT called
    }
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
        // redirect into the run's single slot (R1 / R3). Step 6.2: the slot
        // name is fixed from the squad leader before the FIRST save.
        ensureRunSlotNamed(_ReturnAddress());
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
        else if (s_state == STATE_DEAD)
        {
            if (signalBefore == 4)
            {
                // Pause-menu New Game is the player's own way out of a dead
                // run (no quit-to-menu exists): starts a fresh run.
                startNewRun(caller, true);
            }
            else
            {
                // 7.1b.4: no saves and no loads for a dead run (the menu
                // gate below already blocks a later load of the DEAD slot).
                self->signal = 0;
                self->delay = 0;
                blocked = true;
                klog::line(caller, "GATE BLOCK",
                    "execute(signal=%d) blocked: run is DEAD", signalBefore);
                hud("Ironman: the run is over - saving and loading are blocked.");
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
    // pipeline nulled it between two ticks), close LOADING the same way;
    // and show the deferred Step 6.5 message box (0.7.1 fix).
    orig_execute(self);
    if (self && s_state == STATE_LOADING && self->signal == 0)
        enterSession(_ReturnAddress());
    showPendingMenuBox(_ReturnAddress());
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
    // Step 7: STATE_DEAD keeps the vanilla timer frozen too (belt and braces
    // for 7.1b.4 - the save detour blocks everything anyway).
    if ((s_state == STATE_IN_SESSION || s_state == STATE_DEAD) && !s_runId.empty())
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
    if ((s_state == STATE_IN_SESSION || s_state == STATE_DEAD) && !s_runId.empty())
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
    if ((s_state == STATE_IN_SESSION || s_state == STATE_DEAD) && !s_runId.empty())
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
    if ((s_state == STATE_IN_SESSION || s_state == STATE_DEAD) && !s_runId.empty())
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

// Step 6.1a - quit-path discovery. exitGame moved here from the tracer
// (gate 12 -> 13, tracer 19 -> 18, hub 1 = 32 total, D14 kept), restart is a
// NEW hook (gate 13 -> 14, total 33). Both only log unconditionally ("GATE
// QUIT" lines, visible in release builds too): the real quit-to-menu /
// quit-to-desktop chains are still unobserved, so the first job of Step 6 is
// to see which of these fire and in what order relative to shutDown (tracer)
// and the SaveManager pipeline. No behaviour change until 6.1b.
// 0.7.8: every quit-path hook dumps the captured stack (logQuitStack below,
// declared above all its users - C3861 lesson).

// 0.7.8: walk the stack from a quit-path hook and log every frame as
// "module +offset" (exe frames = true RVAs). Discovery tool for the real
// quit chain: callerRVA alone is meaningless when the caller is another
// module (RE_Kenshi / KenshiExtender / CRT), which the 0.7.6 / 0.7.7
// traces proved for cleanup / shutDown / clearGUI.
void logQuitStack(const char* via)
{
    void* frames[16];
    const USHORT n = CaptureStackBackTrace(0, 16, frames, 0);
    for (USHORT i = 0; i < n; ++i)
    {
        HMODULE mod = 0;
        char path[MAX_PATH] = "?";
        unsigned long long off = 0;
        if (GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                (LPCWSTR)frames[i], &mod) && mod != 0)
        {
            GetModuleFileNameA(mod, path, MAX_PATH);
            const char* base = path;
            for (const char* p = path; *p != '\0'; ++p)
                if (*p == '\\' || *p == '/')
                    base = p + 1;
            off = (unsigned long long)((char*)frames[i] - (char*)mod);
            klog::line(0, "GATE QUIT", "%s stack[%u] %s +0x%I64x",
                via, (unsigned)i, base, off);
        }
        else
        {
            klog::line(0, "GATE QUIT", "%s stack[%u] raw=0x%I64x (no module)",
                via, (unsigned)i, (unsigned long long)frames[i]);
        }
    }
}

void (*orig_title_exitGame)(TitleScreen*, MyGUI::Widget*);
void hook_title_exitGame(TitleScreen* self, MyGUI::Widget* sender)
{
    klog::line(_ReturnAddress(), "GATE QUIT",
        "TitleScreen::exitGame this=%p sender=%p state=%s run=%d",
        (void*)self, (void*)sender, stateName(s_state), s_runId.empty() ? 0 : 1);
    logQuitStack("exitGame"); // 0.7.8: the real caller chain
    orig_title_exitGame(self, sender);
}

void (*orig_gui_restart)(ForgottenGUI*);
void hook_gui_restart(ForgottenGUI* self)
{
    klog::line(_ReturnAddress(), "GATE QUIT",
        "ForgottenGUI::restart this=%p state=%s run=%d",
        (void*)self, stateName(s_state), s_runId.empty() ? 0 : 1);
    orig_gui_restart(self);
}

// 0.7.6: teardown-order diagnostics for the Save & Quit investigation.
// resetGame / _clearAndDestroyGameWorldStuff / clearAndReset are already
// covered by the tracer hooks (B7/B8/B10); these two bracket the GUI and
// save-worker teardown around ForgottenGUI::shutDown. Log-only, one line
// per event, release-safe.
// 0.7.8: each quit-path hook also dumps the captured stack (logQuitStack)
// because the callerRVA values proved to be from ANOTHER MODULE (garbage
// after subtracting the exe base) - see the QuitPhase comment.

void (*orig_gui_clearGUI)(ForgottenGUI*);
void hook_gui_clearGUI(ForgottenGUI* self)
{
    klog::line(_ReturnAddress(), "GATE QUIT",
        "ForgottenGUI::clearGUI this=%p state=%s run=%d",
        (void*)self, stateName(s_state), s_runId.empty() ? 0 : 1);
    logQuitStack("clearGUI"); // 0.7.8: the real caller chain
    orig_gui_clearGUI(self);
}

void (*orig_sfs_cleanup)(SaveFileSystem*, bool);
void hook_sfs_cleanup(SaveFileSystem* self, bool full)
{
    klog::line(_ReturnAddress(), "GATE QUIT",
        "SaveFileSystem::cleanup this=%p full=%d state=%d busy=%d",
        (void*)self, full ? 1 : 0,
        (self != 0) ? (int)self->state : -1,
        (self != 0) ? (self->busy() ? 1 : 0) : -1);
    if (full) // the teardown pass (not a per-save reset): walk the stack
        logQuitStack("cleanup"); // 0.7.8: earliest observed teardown event
    orig_sfs_cleanup(self, full);
}

// Step 6.1b diagnostics: dump the SaveManager / SaveFileSystem state at the
// Save & Quit phase transitions (called from the quit state machine in
// onGameTick). Trace evidence (traces/step6_cyrillic_fail.txt, 0.7.3): the
// delay=1 (arming) AND the delay=0 (performing, runs saveGame) execute both
// come from the world tick 0x7880b6 - save() itself never performs the
// save. The 0.7.7 protocol relies on exactly that: the engine's own tick
// execute performs the deferred Save & Quit save.
void logSaveQuitState(const char* phase)
{
    SaveManager* sm = SaveManager::getSingleton();
    SaveFileSystem* sfs = SaveFileSystem::getSingleton();
    GameWorld* gw = ou;
    const int signal = sm ? sm->signal : -1;
    const int flags  = sm ? sm->flags  : -1;
    const int delay  = sm ? sm->delay  : -1;
    const char* name = (sm && !sm->name.empty()) ? sm->name.c_str() : "";
    const char* loc  = (sm && !sm->location.empty()) ? sm->location.c_str() : "";
    const int pausedGame = (gw != 0) ? (gw->paused != 0 ? 1 : 0) : -1;
    const int pausedGui  = (gui != 0 && gui->isPaused()) ? 1 : 0;
    const int busy   = sfs ? (sfs->busy() ? 1 : 0) : -1;
    const int state  = sfs ? (int)sfs->state : -1;
    klog::line(0, "GATE QUIT",
        "Save & Quit %s: signal=%d flags=0x%x delay=%d name=\"%s\" "
        "location=\"%s\" paused(game=%d gui=%d) sfs(busy=%d state=%d)",
        phase, signal, flags, delay, name, loc, pausedGame, pausedGui,
        busy, state);
}

// Step 6.1b, hook 15 (moved from the tracer). shutDown is the LAST hook on
// every exit path (traces step6_quitA/B). 0.7.7: shutDown NO LONGER saves -
// the 0.7.6 trace (traces/step6_076_quit.txt) proved that by the time
// shutDown runs the engine has already destroyed the save pipeline
// (SaveFileSystem::cleanup full=1 fires ~200 ms EARLIER, in the Ogre frame
// callback) and every engine call made there faults 0xc0000005. 0.7.9: the
// stacks (traces/step6_078_stack.txt) completed the picture - main() has
// already RETURNED when shutDown runs (it is a CRT atexit handler), so no
// world tick and no save can follow it. The save lives on the world tick via
// the quit state machine (QuitPhase) and shutDown only logs (and warns when
// an unsaved run reaches it through a path without a confirmation: Alt-F4 /
// Esc on the title screen set the same engine flag without Save & Quit).
void (*orig_guiShutDown)(ForgottenGUI*);
void hook_guiShutDown(ForgottenGUI* self)
{
    klog::line(_ReturnAddress(), "GATE QUIT",
        "ForgottenGUI::shutDown this=%p state=%s run=%d phase=%d",
        (void*)self, stateName(s_state), s_runId.empty() ? 0 : 1,
        (int)s_quitPhase);
    logQuitStack("shutDown"); // 0.7.8: the real caller chain
    if (s_state == STATE_IN_SESSION && !s_runId.empty() && s_quitPhase == QUIT_NONE
        && !s_quitSettled)
    {
        // Exit path without a Save & Quit (Alt-F4 / window close): main()
        // has already returned, SaveFileSystem::cleanup(full=1) has already
        // run - saving here is impossible. Log and pass on.
        s_nextAutoSaveAt = 0;
        klog::line(_ReturnAddress(), "GATE QUIT",
            "shutDown with an unsaved run and no quit confirmation seen (Alt-F4?): "
            "Save & Quit skipped - the engine itself saves nothing on exit");
    }
    orig_guiShutDown(self);
}

// ------------------------------------------------------------------ 0.7.9
// Hook 18: the confirmed-quit handler (see the QuitPhase comment for the
// chain). pause-menu onExitConfirmed(int) is a non-virtual member function
// that is not an SDK symbol, and it lives in the binary the RE_Kenshi loader
// actually runs: RE_Kenshi\Kenshi_x64.exe ("Kenshi 1.0.65 - x64 (Newland)",
// PE TimeDateStamp 0x65D604D7, SizeOfImage 0x232C000, MD5 DF4A5A7E...).
// NOT the game dir's kenshi_x64.exe (1.0.68, different code layout).
// Pinned raw address + byte signatures (target: that binary only):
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
 
// 0.7.10 (owner decision, 2026-12-12): the Save & Quit save now runs with
// the game PAUSED (the vanilla pause-menu save state) instead of unpausing
// for the save duration - the world must not run unattended while the exit
// save is in flight. The 0.7.5/0.7.6 unpause machinery (GameWorld::
// userPause(false) + getPausePanel()->removeWidgetModal/setVisible) is
// removed as dead code: the 0.7.9 root cause proved the 0.7.4/0.7.5 fault
// was the save running at shutDown (CRT atexit, pipeline destroyed), not
// the paused state itself; on a live world tick a GUI-paused save is the
// exact state the vanilla pause-menu manual save runs in.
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
    // ------------------------------------------------------------------
    // Step 6.1b (0.7.7): deferred Save & Quit state machine (see the
    // QuitPhase comment above). Runs FIRST: while a quit is in flight no
    // other tick business (intro HUD / periodic timer) may interfere.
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
            // 0.7.10: no unpause - the save runs in the engine's pause-menu
            // save state, the world stays frozen during the exit save.
            // Player feedback: the game is saving, then exits.
            s_lastHudTick = GetTickCount() - c_hudThrottleMs; // bypass the throttle
            hud("Ironman: saving before quit...");
            logSaveQuitState("tick before save");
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
        return;
    }

    // ------------------------------------------------------------------
    // Step 7.1a: permadeath trigger. The sensor polls BEFORE this hook
    // (tick.cpp order) and owns the debounce (3 consecutive polls with
    // living == 0); a legacy session never reaches here (run id empty).
    if (s_state == STATE_IN_SESSION && !s_runId.empty()
        && death_sensor::isSquadDead())
        enterDead(0);

    // Step 7.1b (0.8.1): the armed slot quarantine runs on the first tick
    // with an idle SaveFileSystem (see runPendingQuarantine).
    runPendingQuarantine();

    // Deferred intro HUD message. Step 6.4: in addition to the delay (the
    // location banner covers the HUD right after a session starts) the
    // message now waits for the first roster row: the character-creation
    // screen after New Game keeps the roster empty, and the old 3.5 s-only
    // timer fired during creation (owner's note, run 3).
    if (s_introHudAt != 0 && GetTickCount() >= s_introHudAt)
    {
        GameWorld* gw = ou;
        if (rosterReady())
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
            // Step 6.2: fix the slot name from the squad leader before the
            // FIRST save of a fresh run.
            ensureRunSlotNamed(0);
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
    // CP_ACP path (Step 6.2a): the slot name may be non-ASCII now.
    const bool folderExists = (GetFileAttributesA(s_saveDir.c_str())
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
    // Step 7: a DEAD run is never re-registered ALIVE (a save that was in
    // flight when the death was confirmed is the last one the run gets).
    if (s_state == STATE_DEAD)
    {
        s_pendingFinalize = false;
        klog::line(0, "GATE",
            "finalize skipped: run is DEAD (lock untouched, status stays DEAD)");
        return;
    }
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
    // Step 6.1a quit-path discovery (see hook comments above).
    failures += addOneHook("TitleScreen::exitGame",
        (void*)KenshiLib::GetRealAddress(&TitleScreen::exitGame), (void*)hook_title_exitGame, (void**)&orig_title_exitGame);
    failures += addOneHook("ForgottenGUI::restart",
        (void*)KenshiLib::GetRealAddress(&ForgottenGUI::restart), (void*)hook_gui_restart, (void**)&orig_gui_restart);
    // Step 6.1b Save & Quit (moved from the tracer).
    failures += addOneHook("ForgottenGUI::shutDown",
        (void*)KenshiLib::GetRealAddress(&ForgottenGUI::shutDown), (void*)hook_guiShutDown, (void**)&orig_guiShutDown);
    // 0.7.6 teardown-order diagnostics (log-only, see hook comments).
    failures += addOneHook("ForgottenGUI::clearGUI",
        (void*)KenshiLib::GetRealAddress(&ForgottenGUI::clearGUI), (void*)hook_gui_clearGUI, (void**)&orig_gui_clearGUI);
    failures += addOneHook("SaveFileSystem::cleanup",
        (void*)KenshiLib::GetRealAddress(&SaveFileSystem::cleanup), (void*)hook_sfs_cleanup, (void**)&orig_sfs_cleanup);
    // 0.7.9: hook 18 = the confirmed-quit handler, raw address (not an SDK
    // symbol) in the binary the RE_Kenshi loader runs. Verified in memory
    // first: a mismatch is an ErrorLog and Save & Quit stays disabled (the
    // other hooks are unaffected; counted as a failure so the log shows it).
    void* quitConfirm = quitConfirmAddress();
    if (quitConfirm != 0)
        failures += addOneHook("pause-menu onExitConfirmed(int) [raw RVA 0x913050]",
            quitConfirm, (void*)hook_titleExitConfirmed, (void**)&orig_titleExitConfirmed);
    else
        ++failures;

    return failures == 0;
}

} // namespace ironman_gate

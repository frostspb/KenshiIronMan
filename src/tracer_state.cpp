// Step 1 tracer: state pulse / snapshot / one-time dumps (PLAN.md D10, items 1.2-1.3).
//
// pulse(source) is called by the D2/D3 detours after the original. It:
//   - logs the first call of each tick source ("tick source alive"),
//   - runs the one-time dumps when the globals become available,
//   - prints a state snapshot every 5000 ms.
// All game memory reads in the snapshot run under an SEH guard: an access
// violation produces a log line, never a crash of the game process.
// Mutex = boost::mutex: the VC10 STL has no std::mutex (added in VC11);
// boost::thread is already linked for ABI-safe synchronisation.

#if KENSHI_IRONMAN_TRACER

#include "tracer_internal.h"

#pragma warning(push)
#pragma warning(disable: 4100 4127 4482 4481 4512 4091 4005)
#include <Debug.h>
#include <kenshi/Globals.h>
#include <kenshi/SaveManager.h>
#include <kenshi/SaveFileSystem.h>
#include <kenshi/GameWorld.h>
#include <kenshi/PlayerInterface.h>
#include <kenshi/Character.h>
#include <kenshi/KingOfRenderThread.h>
#include <kenshi/gui/ForgottenGUI.h>
#include <kenshi/InputHandler.h>
#include <kenshi/OptionsHolder.h>
#pragma warning(pop)

#include <boost/thread/mutex.hpp>
#include <string.h>
#include <stdio.h>

// PerfTimer.h (via Character.h) has already included <Windows.h> and defined
// these; guard the redefinition to avoid C4005.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace tracer {

namespace {

boost::mutex g_pulseMutex;

// ------------------------------------------------------------------ timing

DWORD s_startTick = 0;

// ------------------------------------------------------------------ removal counter (C4)

volatile LONG s_nonPlayerRemovals = 0;

// ------------------------------------------------------------------ tick sources

const char* s_seenSources[4] = {0, 0, 0, 0};
const int   s_seenSourcesMax = 4;

// ------------------------------------------------------------------ snapshot cadence

DWORD s_lastSnapshotTick = 0;
const DWORD c_snapshotPeriodMs = 5000;

// ------------------------------------------------------------------ one-time dumps

bool   s_pathsDumped = false;
char   s_lastCurrentGame[64] = {0};

size_t s_keyFingerprint = static_cast<size_t>(-1);
unsigned s_keyDumps = 0;
const unsigned c_maxKeyDumps = 3;

// ------------------------------------------------------------------ helpers

// Reads a std::string that lives in game memory into a fixed buffer.
// Only POD fields of the VS2010 std::string layout are touched (0x28 bytes).
bool readGameString(const std::string* s, char* dst, size_t cap)
{
    if (dst == 0 || cap == 0)
        return false;
    dst[0] = '\0';
    if (s == 0)
        return false;
    const char* p = s->c_str();
    if (p == 0)
        return false;
    strncpy_s(dst, cap, p, _TRUNCATE);
    return true;
}

// POD snapshot collected under the SEH guard; formatted outside of it.
struct SnapshotData
{
    const void* titleScreen;

    int guiLoading;
    int guiPaused;

    int gwInitialized;
    int gwResetting;
    int gwPaused;

    int smSignal;
    int smFlags;
    int smDelay;
    float smAutoSaveTimer;
    char smName[64];
    char smLocation[64];
    char smCurrentGame[64];

    int sfsBusy;
    int sfsState;

    unsigned rosterTotal;
    unsigned rosterAlive;
    unsigned rosterKO;
    unsigned rosterDead;
    int rosterValid;
};

// Collects the snapshot. No object requiring unwinding may live in this
// function: __try/__except cannot be mixed with C++ stack unwinding (C2712).
int collectSnapshot(SnapshotData* d)
{
    memset(d, 0, sizeof(SnapshotData));
    __try
    {
        if (au)
            d->titleScreen = au->titleScreen;

        if (gui)
        {
            d->guiLoading = gui->isLoading() ? 1 : 0;
            d->guiPaused  = gui->isPaused() ? 1 : 0;
        }

        GameWorld* w = ou;
        if (w)
        {
            d->gwInitialized = w->initialized ? 1 : 0;
            d->gwResetting   = w->gameResetting ? 1 : 0;
            d->gwPaused      = w->paused ? 1 : 0;

            // Roster: read only while the world is in a stable state.
            PlayerInterface* player = w->player;
            if (player && w->initialized && !w->gameResetting && !(gui && gui->isLoading()))
            {
                const lektor<Character*>& roster = player->playerCharacters;
                if (roster.valid())
                {
                    unsigned total = roster.size();
                    if (total > 512) // sanity cap against a corrupted counter
                        total = 512;
                    d->rosterValid = 1;
                    d->rosterTotal = total;
                    Character* const* chars = roster.begin();
                    for (unsigned i = 0; i < total; ++i)
                    {
                        Character* c = chars[i];
                        if (c == 0)
                            continue;
                        // Direct member reads (MedicalSystem is embedded at 0x458).
                        if (c->medical.dead)
                        {
                            ++d->rosterDead;
                        }
                        else
                        {
                            ++d->rosterAlive;
                            if (c->medical.unconcious)
                                ++d->rosterKO;
                        }
                    }
                }
            }
        }

        SaveManager* sm = SaveManager::getSingleton();
        if (sm)
        {
            d->smSignal = sm->signal;
            d->smFlags = sm->flags;
            d->smDelay = sm->delay;
            d->smAutoSaveTimer = sm->autoSaveTimer;
            readGameString(&sm->name, d->smName, sizeof(d->smName));
            readGameString(&sm->location, d->smLocation, sizeof(d->smLocation));
            readGameString(&sm->currentGame, d->smCurrentGame, sizeof(d->smCurrentGame));
        }

        SaveFileSystem* sfs = SaveFileSystem::getSingleton();
        if (sfs)
        {
            d->sfsBusy = sfs->busy() ? 1 : 0;
            d->sfsState = static_cast<int>(sfs->state);
        }
    }
    __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION
        ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
    {
        return 1;
    }
    return 0;
}

void logSnapshot()
{
    SnapshotData d;
    const int faulted = collectSnapshot(&d);

    logf(0, "SNAPSHOT",
        "title=0x%p guiLoading=%d guiPaused=%d gw.init=%d gw.reset=%d gw.paused=%d "
        "sm.signal=%d sm.flags=0x%x sm.delay=%d sm.name=\"%s\" sm.location=\"%s\" "
        "sm.currentGame=\"%s\" sm.autoSaveTimer=%.1f sfs.busy=%d sfs.state=%d "
        "roster(N/alive/KO/dead)=%u/%u/%u/%u removalsOther=%u%s",
        d.titleScreen, d.guiLoading, d.guiPaused, d.gwInitialized, d.gwResetting, d.gwPaused,
        d.smSignal, d.smFlags, d.smDelay, d.smName, d.smLocation,
        d.smCurrentGame, d.smAutoSaveTimer, d.sfsBusy, d.sfsState,
        d.rosterTotal, d.rosterAlive, d.rosterKO, d.rosterDead, nonPlayerRemovals(),
        faulted ? " [SNAPSHOT FAULTED: access violation ignored]" : "");
}

// ------------------------------------------------------------------ one-time dumps

void maybeDumpKeyBindings()
{
    if (key == 0)
        return;

    // Fingerprint: the sizes of the command / key-name maps.
    const size_t fingerprint =
        (static_cast<size_t>(key->commands.size()) << 16)
        ^ static_cast<size_t>(key->keyNameMap.size());
    if (fingerprint == s_keyFingerprint)
        return;                       // nothing new
    if (s_keyDumps >= c_maxKeyDumps)
        return;                       // dump budget exhausted

    s_keyFingerprint = fingerprint;
    ++s_keyDumps;

    // The maps use Ogre::STLAllocator, so the iterator type cannot be spelled
    // as a plain std::map<...>::iterator; 'auto' (VC10) takes the real type.
    logf(0, "Dump.keys", "BEGIN (commands=%u keyNameMap=%u, dump %u of %u)",
        static_cast<unsigned>(key->commands.size()),
        static_cast<unsigned>(key->keyNameMap.size()), s_keyDumps, c_maxKeyDumps);

    for (auto it = key->commands.begin(); it != key->commands.end(); ++it)
    {
        const InputHandler::Command& c = it->second;
        logf(0, "Dump.cmd", "name=\"%s\" code=%d isKey=%d bound=%d masks=0x%x mode=%d",
            it->first.c_str(), c.code, c.isKey ? 1 : 0, c.bound,
            static_cast<int>(c.masks), static_cast<int>(c.gameMode));
    }

    for (auto it = key->map.begin(); it != key->map.end(); ++it)
    {
        const InputHandler::Command* c = it->second;
        logf(0, "Dump.bound", "key=%d name=\"%s\" isKey=%d",
            it->first, (c != 0) ? c->name.c_str() : "(null)", (c != 0 && c->isKey) ? 1 : 0);
    }

    for (auto it = key->keyNameMap.begin(); it != key->keyNameMap.end(); ++it)
    {
        logf(0, "Dump.keyName", "name=\"%s\" code=%d", it->first.c_str(), it->second);
    }

    logf(0, "Dump.keys", "END");
}

void maybeDumpPaths()
{
    SaveManager* sm = SaveManager::getSingleton();
    if (sm == 0)
        return;

    if (!s_pathsDumped)
    {
        s_pathsDumped = true;
        logf(0, "Dump.paths",
            "currentGame=\"%s\" saveVersion=\"%s\" localSavePath=\"%s\" userSavePath=\"%s\"",
            sm->currentGame.c_str(), sm->saveVersion.c_str(),
            sm->localSavePath.c_str(), sm->userSavePath.c_str());
        if (options)
            logf(0, "Dump.options",
                "autosave=%d autosavetime(min)=%.0f userSaves=%d",
                options->autosave ? 1 : 0, options->autosavetime, options->userSaves ? 1 : 0);
        readGameString(&sm->currentGame, s_lastCurrentGame, sizeof(s_lastCurrentGame));
        return;
    }

    // Re-log currentGame whenever it changes (run / save switch detection).
    char current[64];
    readGameString(&sm->currentGame, current, sizeof(current));
    if (strcmp(current, s_lastCurrentGame) != 0)
    {
        strncpy_s(s_lastCurrentGame, sizeof(s_lastCurrentGame), current, _TRUNCATE);
        logf(0, "Dump.currentGame", "currentGame now \"%s\"", current);
    }
}

} // namespace

// ------------------------------------------------------------------ public interface

void initTiming()
{
    s_startTick = GetTickCount();
    s_lastSnapshotTick = s_startTick;
}

void logf(void* caller, const char* func, const char* fmt, ...)
{
    char msg[1024];
    va_list args;
    va_start(args, fmt);
    _vsnprintf_s(msg, sizeof(msg), _TRUNCATE, fmt, args);
    va_end(args);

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

void pulse(const char* source)
{
    boost::mutex::scoped_lock lock(g_pulseMutex);

    // First call of each tick source -> "tick source alive" marker.
    bool known = false;
    for (int i = 0; i < s_seenSourcesMax; ++i)
    {
        if (s_seenSources[i] == 0)
        {
            s_seenSources[i] = source;
            logf(0, "PULSE", "tick source alive: %s", source);
            break;
        }
        if (strcmp(s_seenSources[i], source) == 0)
        {
            known = true;
            break;
        }
    }
    (void)known; // used for readability only

    // One-time dumps: cheap boolean gates on every pulse.
    maybeDumpKeyBindings();
    maybeDumpPaths();

    // Snapshot every c_snapshotPeriodMs (wrap-safe DWORD arithmetic).
    if ((GetTickCount() - s_lastSnapshotTick) >= c_snapshotPeriodMs)
    {
        s_lastSnapshotTick = GetTickCount();
        logSnapshot();
    }
}

void dumpSaveList(const char* func, const lektor<SaveInfo>& list)
{
    if (!list.valid())
    {
        logf(0, func, "no saves (lektor invalid)");
        return;
    }

    unsigned total = list.size();
    const unsigned cap = total < 60 ? total : 60;
    logf(0, func, "%u save(s)", total);
    const SaveInfo* items = list.begin();
    for (unsigned i = 0; i < cap; ++i)
    {
        const SaveInfo& si = items[i];
        logf(0, func, "save[%u]: name=\"%s\" location=\"%s\" days=%d money=%d",
            i, si.name.c_str(), si.location.c_str(), si.days, si.money);
    }
}

void bumpNonPlayerRemoval()
{
    InterlockedIncrement(&s_nonPlayerRemovals);
}

unsigned nonPlayerRemovals()
{
    return static_cast<unsigned>(s_nonPlayerRemovals);
}

} // namespace tracer

#endif // KENSHI_IRONMAN_TRACER

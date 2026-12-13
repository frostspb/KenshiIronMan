// Death sensor (PLAN.md Step 2.1, approved design 2026-12-10): implementation.
//
// Polls ou->player->playerCharacters every 1500 ms on the game's main thread
// (driven by the tick hub) and classifies each Character by direct member
// reads (medical.dead / medical.unconcious at Character+0x458, validated by
// the Step 1 traces). Unloaded player squads are counted separately via the
// player faction (PlayerInterface::getFaction -> Faction::unloadedPlatoons),
// because the working hypothesis (to be verified by scenario D) is that their
// Character objects are destroyed and they vanish from the roster.
//
// All game-memory reads of one poll run inside a single SEH-guarded function:
// an access violation produces a log line and skips the poll - never a crash.
// This step is log-only: nothing is blocked, saved or deleted here.

#include "death_sensor.h"
#include "klog.h"

#pragma warning(push)
#pragma warning(disable: 4100 4127 4482 4481 4512 4091 4005)
#include <kenshi/Globals.h>
#include <kenshi/GameWorld.h>
#include <kenshi/PlayerInterface.h>
#include <kenshi/Character.h>
#include <kenshi/Platoon.h>
#include <kenshi/Faction.h>
#include <kenshi/util/lektor.h>
#include <kenshi/gui/ForgottenGUI.h>
#pragma warning(pop)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <string.h>

namespace death_sensor {

namespace {

// ------------------------------------------------------------------ constants

const DWORD  c_pollPeriodMs   = 1500; // poll cadence (design: 1-2 s)
const int    c_confirmPolls   = 3;    // consecutive living==0 polls to confirm
const unsigned c_heartbeatPolls = 20; // ~30 s at 1.5 s per poll
const unsigned c_maxRosterRows  = 64; // rows per poll (design cap)
const unsigned c_maxPlatoons    = 16; // unloaded platoon detail lines

// ------------------------------------------------------------------ state (main thread only)

DWORD s_lastPollTick = 0;
bool  s_exeImageInit = false;
const char* s_exeBase = 0;
unsigned    s_exeSize = 0;

Status s_status = {0};          // last completed poll
int    s_confirmCount = 0;      // consecutive polls with living == 0
bool   s_deadConfirmed = false; // sticky for the run (log-only in this step)
bool   s_deadLogged = false;    // CONFIRMED line printed once

// Pause tracking: reason logged once per pause.
enum PauseReason { PAUSE_NONE = 0, PAUSE_NO_WORLD, PAUSE_RESETTING, PAUSE_LOADING };
PauseReason s_pauseReason = PAUSE_NONE;

// Per-character tracking for event lines (arrival / state change / departure).
struct PrevRow
{
    const Character* c;
    char   name[32];
    int    state;      // CharState
    DWORD  deadSince;  // GetTickCount() when the DEAD state was first seen
};
PrevRow s_prev[64];
unsigned s_prevCount = 0;
bool     s_firstPollAfterPause = true;

// Unloaded-platoon detail lines are (re)printed whenever the set changes.
struct PrevPlatoon
{
    const Platoon* p;
    int cur;
    int orig;
    int isDead;
};
PrevPlatoon s_prevPlat[16];
unsigned s_prevPlatCount = 0;
bool     s_platsPrintedOnce = false;

// Active-platoon detail lines: printed whenever the set (or counters) change.
PrevPlatoon s_prevAPlat[16];
unsigned s_prevAPlatCount = 0;
bool     s_aPlatsPrintedOnce = false;

// ------------------------------------------------------------------ exe image bounds

// kenshi_x64.exe [base, base+SizeOfImage): the vtable of every live engine
// Character object must point inside this range. Computed once, lazily.
void initExeImage()
{
    if (s_exeImageInit)
        return;
    __try
    {
        const char* base = (const char*)GetModuleHandleW(NULL);
        const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
        const IMAGE_NT_HEADERS* nt =
            (const IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
        s_exeBase = base;
        s_exeSize = nt->OptionalHeader.SizeOfImage;
        s_exeImageInit = true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        // Leave s_exeImageInit false: every vtable check fails -> all INVALID.
    }
}

bool vtableInExeImage(const void* object)
{
    if (!s_exeImageInit || object == 0)
        return false;
    // First 8 bytes of a polymorphic RootObjectBase = vtable pointer.
    const void* const* vt = (const void* const*)object;
    const char* p = (const char*)(*vt);
    return p >= s_exeBase && p < (s_exeBase + s_exeSize);
}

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

// ------------------------------------------------------------------ poll data (POD)

// POD poll result collected under the SEH guard; formatted outside of it.
// No object requiring unwinding may live in the collecting function:
// __try/__except cannot be mixed with C++ stack unwinding (C2712).
struct PollData
{
    struct Row
    {
        const Character* c;
        const void* platoon;   // Character::platoon (ActivePlatoon*)
        char name[32];
        int  state;            // CharState
        int  vtOk;
        DWORD deadSince;       // carried over from the previous poll (DEAD)
    };
    Row rows[c_maxRosterRows];
    unsigned total;   // lektor size (may exceed the row cap)
    unsigned alive, ko, dead, invalid;

    int factionOk;             // getFaction() returned a usable faction
    unsigned activePlatoons, unloadedPlatoons, unloadedMembers;
    struct Plat
    {
        const Platoon* p;
        char id[32];           // Platoon::stringID
        int cur, orig, isDead;
    };
    Plat plats[c_maxPlatoons];  // unloaded
    Plat aPlats[c_maxPlatoons]; // active (composition diagnosis: an active
                                // Platoon may have NO roster rows at all)
};

// Classifies one character row; returns the CharState.
int classifyRow(PollData* d, PollData::Row* r)
{
    if (!vtableInExeImage(r->c))
    {
        ++d->invalid;
        return STATE_INVALID;
    }
    // Direct member reads (MedicalSystem is embedded by value at 0x458).
    if (r->c->medical.dead)
    {
        ++d->dead;
        return STATE_DEAD;
    }
    if (r->c->medical.unconcious)
    {
        ++d->ko;
        return STATE_KO;
    }
    ++d->alive;
    return STATE_ALIVE;
}

// Collects one poll. Returns 0 on success, 1 on an access violation.
int collectPoll(PollData* d)
{
    memset(d, 0, sizeof(PollData));
    __try
    {
        const GameWorld* w = ou;
        PlayerInterface* player = w->player;

        // ---- roster -------------------------------------------------------
        const lektor<Character*>& roster = player->playerCharacters;
        if (roster.valid())
        {
            d->total = roster.size();
            const unsigned rows =
                (d->total < c_maxRosterRows) ? d->total : c_maxRosterRows;
            Character* const* chars = roster.begin();
            for (unsigned i = 0; i < rows; ++i)
            {
                PollData::Row* r = &d->rows[i];
                r->c = chars[i];
                if (r->c == 0)
                    continue;
                r->platoon = r->c->platoon;
                r->vtOk = vtableInExeImage(r->c) ? 1 : 0;
                readGameString(&r->c->displayName, r->name, sizeof(r->name));
                r->state = classifyRow(d, r);
                if (r->state == STATE_DEAD)
                {
                    // Carry the "dead since" timestamp over from the previous
                    // poll (a dead entry may linger in the roster).
                    for (unsigned k = 0; k < s_prevCount; ++k)
                        if (s_prev[k].c == r->c && s_prev[k].state == STATE_DEAD)
                        {
                            r->deadSince = s_prev[k].deadSince;
                            break;
                        }
                    if (r->deadSince == 0)
                        r->deadSince = GetTickCount();
                }
            }
            for (unsigned i = c_maxRosterRows; i < d->total && i < 512; ++i)
            {
                // Count-only for rows beyond the detail cap (sanity: <= 512).
                PollData::Row tmp;
                memset(&tmp, 0, sizeof(tmp));
                tmp.c = chars[i];
                if (tmp.c != 0)
                    classifyRow(d, &tmp);
            }
        }

        // ---- player faction platoons --------------------------------------
        Faction* faction = player->getFaction();
        if (faction)
        {
            d->factionOk = 1;
            if (faction->activePlatoons.valid())
            {
                const lektor<Platoon*>& ap = faction->activePlatoons;
                d->activePlatoons = ap.size();
                const unsigned n =
                    (d->activePlatoons < c_maxPlatoons) ? d->activePlatoons : c_maxPlatoons;
                Platoon* const* aps = ap.begin();
                for (unsigned i = 0; i < n; ++i)
                {
                    PollData::Plat* pd = &d->aPlats[i];
                    pd->p = aps[i];
                    if (pd->p == 0)
                        continue;
                    readGameString(&pd->p->stringID, pd->id, sizeof(pd->id));
                    pd->cur = pd->p->_characterCountCurrent;
                    pd->orig = pd->p->_characterCountOriginal;
                    pd->isDead = pd->p->isDead ? 1 : 0;
                }
            }
            if (faction->unloadedPlatoons.valid())
            {
                const lektor<Platoon*>& up = faction->unloadedPlatoons;
                d->unloadedPlatoons = up.size();
                const unsigned n =
                    (d->unloadedPlatoons < c_maxPlatoons) ? d->unloadedPlatoons : c_maxPlatoons;
                Platoon* const* plats = up.begin();
                for (unsigned i = 0; i < n; ++i)
                {
                    PollData::Plat* pd = &d->plats[i];
                    pd->p = plats[i];
                    if (pd->p == 0)
                        continue;
                    readGameString(&pd->p->stringID, pd->id, sizeof(pd->id));
                    pd->cur = pd->p->_characterCountCurrent;
                    pd->orig = pd->p->_characterCountOriginal;
                    pd->isDead = pd->p->isDead ? 1 : 0;
                    d->unloadedMembers += (pd->cur > 0) ? (unsigned)pd->cur : 0;
                }
                // Rows beyond the detail cap still count towards the members.
                for (unsigned i = c_maxPlatoons; i < d->unloadedPlatoons; ++i)
                {
                    const Platoon* p = plats[i];
                    if (p && p->_characterCountCurrent > 0)
                        d->unloadedMembers += (unsigned)p->_characterCountCurrent;
                }
            }
        }
    }
    __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION
        ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
    {
        return 1;
    }
    return 0;
}

// ------------------------------------------------------------------ formatting helpers

const char* stateName(int s)
{
    switch (s)
    {
        case STATE_DEAD:     return "DEAD";
        case STATE_KO:       return "KO";
        case STATE_ALIVE:    return "ALIVE";
        default:             return "INVALID";
    }
}

const char* verdictName(int v)
{
    switch (v)
    {
        case VERDICT_PENDING:       return "PENDING";
        case VERDICT_DEAD_CONFIRMED: return "DEAD CONFIRMED";
        default:                    return "OK";
    }
}

void logStatusLine(const PollData& d)
{
    klog::line(0, "SENSOR",
        "poll total=%u alive=%u ko=%u dead=%u invalid=%u | "
        "platoons active=%u unloaded=%u unloadedMembers=%u | living=%u verdict=%s",
        d.total, d.alive, d.ko, d.dead, d.invalid,
        d.activePlatoons, d.unloadedPlatoons, d.unloadedMembers,
        s_status.living, verdictName(s_status.verdict));
}

void logCharLine(const PollData::Row& r)
{
    klog::line(0, "SENSOR.char",
        "name=\"%s\" state=%s dead=%d ko=%d platoon=0x%p vtOk=%d",
        r.name, stateName(r.state),
        r.state == STATE_DEAD ? 1 : 0, r.state == STATE_KO ? 1 : 0,
        r.platoon, r.vtOk);
}

// ------------------------------------------------------------------ poll driver

// Returns false (and logs the reason once per pause) while the world is not
// in a stable state for reading the roster.
bool worldReady()
{
    const GameWorld* w = ou;
    if (w == 0 || w->player == 0 || !w->initialized)
    {
        if (s_pauseReason != PAUSE_NO_WORLD)
        {
            s_pauseReason = PAUSE_NO_WORLD;
            klog::line(0, "SENSOR", "paused: world not ready (ou/player null or not initialized)");
        }
        return false;
    }
    if (w->gameResetting)
    {
        if (s_pauseReason != PAUSE_RESETTING)
        {
            s_pauseReason = PAUSE_RESETTING;
            klog::line(0, "SENSOR", "paused: gameResetting");
        }
        return false;
    }
    if (gui && gui->isLoading())
    {
        if (s_pauseReason != PAUSE_LOADING)
        {
            s_pauseReason = PAUSE_LOADING;
            klog::line(0, "SENSOR", "paused: gui->isLoading()");
        }
        return false;
    }
    if (s_pauseReason != PAUSE_NONE)
        s_pauseReason = PAUSE_NONE; // resume; the next poll re-lists everybody
    return true;
}

void runPoll()
{
    PollData d;
    if (collectPoll(&d) != 0)
    {
        klog::line(0, "SENSOR", "poll FAULTED: access violation ignored, poll skipped");
        return;
    }
    if (d.total > c_maxRosterRows)
        klog::line(0, "SENSOR", "roster truncated: %u rows, detail lines for the first %u",
            d.total, c_maxRosterRows);
    if (!d.factionOk)
        klog::line(0, "SENSOR", "player faction unavailable: platoon counters skipped, verdict from roster only");

    // ---- verdict ---------------------------------------------------------
    // R6 / Step 7.1: confirmation requires a non-empty ROSTER. The platoon
    // lists alone must NOT confirm: after a load / new game the roster fills
    // late while activePlatoons is already > 0, which produced a false
    // "SQUAD DEAD CONFIRMED" at +51 s in traces/step2_sensor.txt. Unloaded
    // members add to living, so they can only PREVENT a confirmation.
    const bool nonEmpty = (d.total > 0);
    s_status.total = d.total;
    s_status.alive = d.alive;
    s_status.ko = d.ko;
    s_status.dead = d.dead;
    s_status.invalid = d.invalid;
    s_status.activePlatoons = d.activePlatoons;
    s_status.unloadedPlatoons = d.unloadedPlatoons;
    s_status.unloadedMembers = d.unloadedMembers;
    s_status.living = d.alive + d.ko + d.unloadedMembers; // R6: KO counts as alive
    ++s_status.polls;

    if (nonEmpty && s_status.living == 0)
    {
        ++s_confirmCount;
        if (s_confirmCount >= c_confirmPolls)
        {
            s_deadConfirmed = true;
            s_status.verdict = VERDICT_DEAD_CONFIRMED;
            if (!s_deadLogged)
            {
                s_deadLogged = true;
                klog::line(0, "SENSOR",
                    "SQUAD DEAD CONFIRMED (living=0 for %d polls) - handed over to the ironman gate (Step 7)",
                    s_confirmCount);
            }
        }
        else
        {
            s_status.verdict = VERDICT_PENDING;
        }
    }
    else
    {
        s_confirmCount = 0;
        s_status.verdict = VERDICT_OK;
        s_deadLogged = false; // a living episode ended: next episode logs again
    }

    // ---- changed? (status line on change + heartbeat every 20 polls) -----
    const unsigned heartbeats = s_status.polls % c_heartbeatPolls;
    static unsigned s_lastCounts[7] = {0, 0, 0, 0, 0, 0, 0};
    const unsigned now[7] = {d.alive, d.ko, d.dead, d.invalid, d.activePlatoons, d.unloadedPlatoons, d.unloadedMembers};
    bool changed = false;
    for (int i = 0; i < 7; ++i)
        if (now[i] != s_lastCounts[i]) { changed = true; s_lastCounts[i] = now[i]; }
    if (changed || heartbeats == 0)
        logStatusLine(d);

    // ---- per-character events --------------------------------------------
    // Arrival / state change lines (and the full list on the first poll).
    for (unsigned i = 0; i < c_maxRosterRows && i < d.total; ++i)
    {
        const PollData::Row* r = &d.rows[i];
        if (r->c == 0)
            continue;

        const PrevRow* prev = 0;
        for (unsigned k = 0; k < s_prevCount; ++k)
            if (s_prev[k].c == r->c) { prev = &s_prev[k]; break; }

        if (prev == 0)
        {
            logCharLine(*r); // arrival (or the first poll after a pause)
        }
        else if (prev->state != r->state)
        {
            klog::line(0, "SENSOR.event", "name=\"%s\" %s -> %s",
                r->name, stateName(prev->state), stateName(r->state));
            if (r->state != STATE_DEAD)
                logCharLine(*r);
        }
    }

    // Departure lines: previous rows gone from the roster.
    for (unsigned k = 0; k < s_prevCount; ++k)
    {
        const Character* gone = s_prev[k].c;
        bool stillThere = false;
        for (unsigned i = 0; i < c_maxRosterRows && i < d.total; ++i)
            if (d.rows[i].c == gone) { stillThere = true; break; }
        if (!stillThere)
        {
            const DWORD deadFor = (s_prev[k].state == STATE_DEAD && s_prev[k].deadSince != 0)
                ? (GetTickCount() - s_prev[k].deadSince) / 1000
                : 0;
            klog::line(0, "SENSOR.event", "-roster name=\"%s\" state=%s deadFor=%us",
                s_prev[k].name, stateName(s_prev[k].state), deadFor);
        }
    }

    // Store this poll as the new "previous".
    s_prevCount = (d.total < c_maxRosterRows) ? d.total : c_maxRosterRows;
    for (unsigned i = 0; i < s_prevCount; ++i)
    {
        s_prev[i].c = d.rows[i].c;
        if (d.rows[i].c == 0)
        {
            s_prev[i].name[0] = '\0';
            s_prev[i].state = STATE_INVALID;
            s_prev[i].deadSince = 0;
            continue;
        }
        strncpy_s(s_prev[i].name, sizeof(s_prev[i].name), d.rows[i].name, _TRUNCATE);
        s_prev[i].state = d.rows[i].state;
        s_prev[i].deadSince = d.rows[i].deadSince;
    }

    // ---- unloaded platoon detail lines ------------------------------------
    // Printed whenever the set (or its counters) changes.
    bool platsChanged = !s_platsPrintedOnce;
    if (s_prevPlatCount != d.unloadedPlatoons && d.unloadedPlatoons < c_maxPlatoons
        && s_prevPlatCount < c_maxPlatoons)
        platsChanged = true;
    for (unsigned i = 0; i < d.unloadedPlatoons && i < c_maxPlatoons; ++i)
    {
        if (i >= s_prevPlatCount) { platsChanged = true; break; }
        if (s_prevPlat[i].p != d.plats[i].p
            || s_prevPlat[i].cur != d.plats[i].cur
            || s_prevPlat[i].orig != d.plats[i].orig
            || s_prevPlat[i].isDead != d.plats[i].isDead)
        {
            platsChanged = true;
            break;
        }
    }
    if (platsChanged)
    {
        s_platsPrintedOnce = true;
        for (unsigned i = 0; i < d.unloadedPlatoons && i < c_maxPlatoons; ++i)
        {
            if (d.plats[i].p == 0)
                continue;
            klog::line(0, "SENSOR.platoon",
                "unloaded[%u] id=\"%s\" cur=%d orig=%d isDead=%d ptr=0x%p",
                i, d.plats[i].id, d.plats[i].cur, d.plats[i].orig,
                d.plats[i].isDead, d.plats[i].p);
        }
    }
    s_prevPlatCount = (d.unloadedPlatoons < c_maxPlatoons) ? d.unloadedPlatoons : c_maxPlatoons;
    for (unsigned i = 0; i < s_prevPlatCount; ++i)
    {
        s_prevPlat[i].p = d.plats[i].p;
        s_prevPlat[i].cur = d.plats[i].cur;
        s_prevPlat[i].orig = d.plats[i].orig;
        s_prevPlat[i].isDead = d.plats[i].isDead;
    }

    // ---- active platoon detail lines (composition diagnosis) --------------
    // Finding from traces/step2_sensor.txt: an active Platoon may exist with
    // NO rows in playerCharacters (transient / unloading). Detail lines make
    // its identity and counts visible while diagnosing scenario D.
    bool aPlatsChanged = !s_aPlatsPrintedOnce;
    if (s_prevAPlatCount != d.activePlatoons && d.activePlatoons < c_maxPlatoons
        && s_prevAPlatCount < c_maxPlatoons)
        aPlatsChanged = true;
    for (unsigned i = 0; i < d.activePlatoons && i < c_maxPlatoons; ++i)
    {
        if (i >= s_prevAPlatCount) { aPlatsChanged = true; break; }
        if (s_prevAPlat[i].p != d.aPlats[i].p
            || s_prevAPlat[i].cur != d.aPlats[i].cur
            || s_prevAPlat[i].orig != d.aPlats[i].orig
            || s_prevAPlat[i].isDead != d.aPlats[i].isDead)
        {
            aPlatsChanged = true;
            break;
        }
    }
    if (aPlatsChanged)
    {
        s_aPlatsPrintedOnce = true;
        if (d.activePlatoons == 0)
            klog::line(0, "SENSOR.platoon", "active platoons: none");
        for (unsigned i = 0; i < d.activePlatoons && i < c_maxPlatoons; ++i)
        {
            if (d.aPlats[i].p == 0)
                continue;
            klog::line(0, "SENSOR.platoon",
                "active[%u] id=\"%s\" cur=%d orig=%d isDead=%d ptr=0x%p",
                i, d.aPlats[i].id, d.aPlats[i].cur, d.aPlats[i].orig,
                d.aPlats[i].isDead, d.aPlats[i].p);
        }
    }
    s_prevAPlatCount = (d.activePlatoons < c_maxPlatoons) ? d.activePlatoons : c_maxPlatoons;
    for (unsigned i = 0; i < s_prevAPlatCount; ++i)
    {
        s_prevAPlat[i].p = d.aPlats[i].p;
        s_prevAPlat[i].cur = d.aPlats[i].cur;
        s_prevAPlat[i].orig = d.aPlats[i].orig;
        s_prevAPlat[i].isDead = d.aPlats[i].isDead;
    }

    // After a pause the first poll lists everybody (handled above by the
    // emptied s_prev table); clear the flag.
    s_firstPollAfterPause = false;
}

} // namespace

// ------------------------------------------------------------------ public interface

void onGameTick()
{
    initExeImage();

    // Wrap-safe DWORD arithmetic; one poll per period at most.
    if ((GetTickCount() - s_lastPollTick) < c_pollPeriodMs)
        return;
    s_lastPollTick = GetTickCount();

    if (!worldReady())
    {
        // While paused the previous table goes stale: forget it so that the
        // first valid poll re-lists every character.
        s_prevCount = 0;
        s_prevPlatCount = 0;
        s_platsPrintedOnce = false;
        s_prevAPlatCount = 0;
        s_aPlatsPrintedOnce = false;
        s_status.paused = 1;
        return;
    }
    s_status.paused = 0;
    runPoll();
}

Status status()
{
    return s_status;
}

bool isSquadDead()
{
    return s_deadConfirmed;
}

void reset()
{
    // New session (ironman_gate): forget the verdict, the previous tables
    // and the counters. The next poll re-lists everyone (a fresh session
    // starts with a pause anyway while the world reloads).
    memset(&s_status, 0, sizeof(s_status));
    s_confirmCount = 0;
    s_deadConfirmed = false;
    s_deadLogged = false;
    s_pauseReason = PAUSE_NONE;
    s_lastPollTick = 0;
    s_prevCount = 0;
    s_firstPollAfterPause = true;
    s_prevPlatCount = 0;
    s_platsPrintedOnce = false;
    s_prevAPlatCount = 0;
    s_aPlatsPrintedOnce = false;
}

} // namespace death_sensor

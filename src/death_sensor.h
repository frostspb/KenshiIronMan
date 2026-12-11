#pragma once

// Death sensor (PLAN.md Step 2.1, approved design 2026-12-10).
//
// A permanent, LOG-ONLY module that polls the player roster every 1.5 s from
// the tick hub, classifies its members (ALIVE / KO / DEAD / INVALID), counts
// the player faction's unloaded squads separately and detects "squad dead".
// No behaviour change: the verdict is only logged here (marking the run DEAD
// and the kick to the main menu belong to Step 7).
//
// R6 rules: KO / coma counts as ALIVE; living members == 0 (roster alive +
// members inside unloaded platoons) for 3 consecutive polls -> squad dead.

namespace death_sensor
{
    // Character classification of one roster row.
    enum CharState
    {
        STATE_INVALID = 0, // stale pointer: vtable outside kenshi_x64.exe
        STATE_DEAD,        // medical.dead
        STATE_KO,          // medical.unconcious (SDK spelling)
        STATE_ALIVE
    };

    // Squad verdict of the last completed poll.
    enum Verdict
    {
        VERDICT_OK = 0,        // living > 0
        VERDICT_PENDING,       // living == 0, confirmation polls not reached yet
        VERDICT_DEAD_CONFIRMED // living == 0 for 3 consecutive polls
    };

    // POD copy of the last completed poll (public interface for Steps 3-7).
    struct Status
    {
        unsigned total;         // roster rows seen this poll (<= 64)
        unsigned alive;
        unsigned ko;
        unsigned dead;
        unsigned invalid;

        unsigned activePlatoons;   // player faction, lektor<Platoon*> 0x208
        unsigned unloadedPlatoons; // player faction, lektor<Platoon*> 0x220
        unsigned unloadedMembers;  // sum of Platoon::_characterCountCurrent

        unsigned living;  // alive + ko (roster; R6: KO counts as alive) + unloadedMembers
        int verdict;      // Verdict
        int paused;       // 1 while the world is not in a stable state
        unsigned polls;   // completed polls since plugin start
    };

    // Called by the tick hub after the original world tick. All sensor state
    // lives on the main thread - no mutex (single-threaded call chain).
    void onGameTick();

    // Last completed poll (zeros before the first poll).
    Status status();

    // True after 3 consecutive polls with living == 0. Sticky for the run.
    bool isSquadDead();

    // Forgets the verdict, the previous character/platoon tables and the
    // counters; called by ironman_gate when a session starts or ends.
    void reset();
}

#pragma once

// Ironman gate (PLAN.md Steps 3-5, D16): the session state machine and the 12
// permanent save/load hooks.
//
//   MAIN_MENU --(execute signal 2/3 from the menu, signal 4 always)--> LOADING
//   LOADING   --(original execute returns with signal back to 0)------> IN_SESSION
//   IN_SESSION--(TitleScreen::_NV_show(true))------------------------> MAIN_MENU
//   DEAD is reserved for Step 7.
//
// Scope of Step 3: block IN-SESSION manual Save/Load/F5/F9/Import, redirect
// autosaves into the run's slot, generate the RunID and write the passport
// (ironman.lock + registry) after a completed autosave. Loads FROM THE MAIN
// MENU are gated too (Step 4, R5): a load/import passes only with a valid
// ironman.lock whose run is not DEAD in the registry. Legacy sessions
// (a save without ironman.lock, D17) keep vanilla autosaves.

namespace ironman_gate
{
    // Installs the 12 permanent hooks. Called from startPlugin() AFTER the
    // tick hub and only on a supported Kenshi version. One detour per
    // address, forever (D14): the 10 hooks moved here from tracer_hooks.cpp
    // + the new SaveManager::showImport + SaveManager::updateAutoSave (Step 5).
    bool install();

    // Called by the tick hub after death_sensor::onGameTick(). Finalizes the
    // passport while a save has just completed and SaveFileSystem is idle
    // (30 s timeout). Step 5: also fires the periodic autosave timer
    // (ironman runs only). No-op otherwise (also no-op in the main menu: the
    // world tick is pulse-dead there).
    void onGameTick();
}

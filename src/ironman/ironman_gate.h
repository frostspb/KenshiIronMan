#pragma once

// Ironman gate (PLAN.md Steps 3-6, D16): the session state machine and the 18
// permanent save/load/quit hooks (12 through Step 5, the Step 6.1a quit-path
// discovery hooks TitleScreen::exitGame / ForgottenGUI::restart,
// ForgottenGUI::shutDown - log-only since 0.7.7, the 0.7.6 teardown
// diagnostics clearGUI/cleanup, and the 0.7.9 raw-address hook of the
// confirmed-quit handler pause-menu onExitConfirmed, RVA 0x913050 in
// RE_Kenshi\Kenshi_x64.exe - verified in memory before hooking).
//
//   MAIN_MENU --(execute signal 2/3 from the menu, signal 4 always)--> LOADING
//   LOADING   --(original execute returns with signal back to 0)------> IN_SESSION
//   IN_SESSION--(TitleScreen::_NV_show(true))------------------------> MAIN_MENU
//   IN_SESSION--(death sensor: living == 0 for 3 polls)--------------> DEAD
//   DEAD      --(TitleScreen::_NV_show(true) / pause-menu New Game)-> MAIN_MENU/LOADING
//   Step 7 (0.8.0): DEAD keeps the player in the world (no kick); all
//   saving is blocked and the run is DEAD in the registry.
//
// Scope of Step 3: block IN-SESSION manual Save/Load/F5/F9/Import, redirect
// autosaves into the run's slot, generate the RunID and write the passport
// (ironman.lock + registry) after a completed autosave. Loads FROM THE MAIN
// MENU are gated too (Step 4, R5): a load/import passes only with a valid
// ironman.lock whose run is not DEAD in the registry. Legacy sessions
// (a save without ironman.lock, D17) keep vanilla autosaves.

namespace ironman_gate
{
    // Installs the 18 permanent hooks. Called from startPlugin() AFTER the
    // tick hub and only on a supported Kenshi version. One detour per
    // game function, forever (D14): the 10 hooks moved here from
    // tracer_hooks.cpp + SaveManager::showImport + SaveManager::updateAutoSave
    // (Step 5) + TitleScreen::exitGame / ForgottenGUI::restart (Step 6.1a)
    // + ForgottenGUI::shutDown (Step 6.1b, log-only) + clearGUI/cleanup
    // (0.7.6 diagnostics) + the confirmed-quit handler (0.7.9, raw address;
    // skipped with an ErrorLog when the running binary does not match the
    // analysed one - the game then quits vanilla).
    bool install();

    // Called by the tick hub after death_sensor::onGameTick(). Finalizes the
    // passport while a save has just completed and SaveFileSystem is idle
    // (30 s timeout). Step 5: also fires the periodic autosave timer
    // (ironman runs only). Step 6.1b (0.7.7): drives the deferred Save &
    // Quit state machine (QuitPhase). No-op otherwise (also no-op in the
    // main menu: the world tick is pulse-dead there).
    void onGameTick();
}

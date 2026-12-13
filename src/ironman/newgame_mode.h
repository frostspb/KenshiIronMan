#pragma once

// newgame_mode (v1.1.0): pure, engine-free state that carries the Ironman
// Mode checkbox decision from the New Game scenario screen into the gate's
// NEWGAME (execute signal 4) branch. Split out as its own TU so the unit
// tests link the same code the plugin ships (Step 8.1b pattern).
//
// Flow:
//   1. The scenario window opens -> the gate_ui tick creates the checkbox
//      (default CHECKED) -> reset() arms the default request.
//   2. A click toggles the tick -> setFromCheckbox(on).
//   3. NewGameWindow::newGameStart (BEGIN) detour -> armBegin() marks the
//      request pending (one-shot).
//   4. execute(signal 4) in MAIN_MENU -> consumeForMenuNewGame(): pending
//      value, else the default (ON). The pause-menu New Game route never
//      touches this module: without a checkbox it stays Ironman (owner
//      decision 2026-12-13: vanilla only via an unchecked scenario box).

namespace newgame_mode
{
    // Checkbox (re)created / window re-opened: back to the default request.
    void reset();

    // Live tick state captured from the checkbox (click handler / BEGIN).
    void setFromCheckbox(bool on);

    // BEGIN clicked: the current request becomes the pending new-game mode.
    void armBegin();

    // Read-only view of the live request (logging; does not consume).
    bool peekRequested();

    // One-shot read for the menu NEWGAME branch. Returns the pending value
    // when BEGIN armed one, otherwise the default (true = Ironman ON).
    bool consumeForMenuNewGame();
}

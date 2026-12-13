#pragma once

// Step 6.5 modal message boxes (Step 8.2 split out of ironman_gate.cpp).
// Own MyGUI window - the engine's ForgottenGUI::messageBox is a DEBUG STUB
// (btn=0 draws a raw [0,0] A/B/C window, the click crashes). Create/destroy
// ONLY on the idle execute tick (0.7.1 lesson), never inside a MyGUI event
// callback; the OK click just sets a flag honored on the next idle tick.

namespace ironman_gate
{
    // Queues a modal box (deferred; safe from inside any detour, including
    // MyGUI click dispatches). Empty text is ignored.
    void menuMessageBox(const char* message);

    // Creates/destroys the pending box. Called from the idle execute tick
    // (signal == 0) only.
    void showPendingMenuBox(void* caller);

    // v1.1.0: the "Ironman Mode" tick box on the New Game scenario screen.
    // Installs the NewGameWindow::newGameStart (BEGIN) detour that captures
    // the checkbox state into newgame_mode. False = hook FAILED.
    bool installNewGameUiHook();

    // v1.1.0: checkbox lifecycle. Called from the idle execute tick only
    // (widgets are created/destroyed there, never inside MyGUI dispatch).
    void newgameUiTick(void* caller);
}

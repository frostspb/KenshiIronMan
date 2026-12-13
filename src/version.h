#pragma once

// Plugin version reported to the RE_Kenshi log at startup.
// 0.4.0-gate: Step 3 (D16/D17) - ironman_passport (RunID / slot / atomic
// ironman.lock + registry writes) and the ironman_gate session state machine
// with the 11 permanent hooks moved from the tracer (+ showImport);
// in-session manual save/load/import blocked, autosaves redirected into the
// 0.4.1-gate: Step 3 fixes from traces/step3_gate{,2}.txt - NEWGAME from the
// pause menu (IN_SESSION) allowed with a session reset, intro HUD message
// deferred ~3.5 s past the location banner.
// 0.5.0-loadgate: Step 4 - R5 menu load gate: menu Load / Continue / Import
// pass the passport check (valid ironman.lock + run not DEAD in the registry;
// lock-less slot with a registry line = tampered -> blocked, otherwise
// legacy D17); checked in the load/import detours and re-checked in execute.
// 0.5.1-loadgate: Step 4 fixes from traces/step4_loadgate{,2}.txt - a LEGACY
// session (no active run) is vanilla: intro HUD suppressed, manual
// save/load/import and the pause-menu buttons pass through, an in-session
// legacy load is vetted + adopted via adoptLoadedSession(); GATE BLOCK reason
// text now matches the verdict.
// 0.6.0-autosave: Step 5 - periodic autosave timer in onGameTick (interval =
// options->autosavetime clamped 1..60 min, fallback 10, options->autosave
// IGNORED); SaveManager::updateAutoSave moved into the gate as hook 12: the
// vanilla autosave timer is frozen in an ironman session; own timer calls
// orig_save(slot, true) with s_saveAuthorized as the in-flight semaphore.
// 0.7.0-savequit: Step 6 - Save & Quit on exit (shutDown hook: orig_save +
// manual orig_execute + bounded SaveFileSystem wait + direct passport write),
// readable slot name "Ironman-<squad leader>" fixed at the first save,
// salted FNV-1a-64 registry checksums (ironman.salt) + registry-desync
// BLOCK_REGISTRY verdict, intro HUD waits for the first roster row (char
// creation), messageBox feedback for blocked menu loads. 6.1a discovery
// hooks exitGame/restart kept as GATE QUIT log lines.
// 0.7.1-savequit: crash fix from traces/step6_crash{,_nolock}.txt - the
// blocked-load messageBox is deferred to the idle execute tick (the load
// detours run inside the MyGUI Load-button click handler; creating the box
// there crashed the game) and the call is SEH-guarded (undocumented btn).
// 0.7.2-savequit: the engine messageBox proved to be a debug stub (btn=0
// draws a raw [0,0] A/B/C window, click crashes, SEH logged FAULT
// 0xc0000005) - replaced with our own modal MyGUI window (Kenshi_WindowCX +
// Kenshi_TextboxPaintedText + Kenshi_Button1, layer "Window"), created and
// destroyed only on the idle execute tick; the OK click sets a flag.
// 0.7.5-savequit: Save & Quit crash fix from traces/step6_074_quit.txt - the
// process faulted inside SaveManager::saveGame when called from shutDown
// (log ended at the saveGame enter-line, no return / execute#2 / TIMEOUT
// lines; the only state difference vs the working autosave was
// paused(game=1 gui=1) - vanilla never saves GUI-paused). Fix: force-unpause
// (GameWorld::paused=0 + ForgottenGUI::showPauseMessage(false)) before
// orig_save, the whole save attempt is SEH-guarded (fault -> log line, no
// silent truncation), and the passport write is gated on the slot folder
// existing (a faulted save must not leave a lock-only folder).
// 0.7.6-savequit: traces/step6_075_quit.txt - the 0.7.5 unpause was the
// wrong API (showPauseMessage does not close the pause panel; paused(gui=1)
// survived and the guarded save still faulted 0xc0000005 with sfs never
// entering SAVING). Now: GameWorld::userPause(false) (the engine
// Resume-button path) + MyGUI modal removal + pause panel hidden before
// the save attempt; unpause itself SEH-guarded; new log-only teardown
// hooks ForgottenGUI::clearGUI + SaveFileSystem::cleanup map the exit
// chain around shutDown for the next iteration if the fault persists.
// 0.7.7-savequit: traces/step6_076_quit.txt - BOTH 0.7.6 attempts (unpause
// AND saveGame) faulted 0xc0000005 inside the MyGUI quit dispatch, and the
// teardown hooks revealed the real killer: SaveFileSystem::cleanup(full=1)
// fires ~200 ms BEFORE ForgottenGUI::shutDown (KingOfRenderThread teardown),
// so the save pipeline is already destroyed when shutDown runs. New
// architecture: the pause-panel Quit click is consumed by a raw-address hook
// of the unnamed quit callback (RVA 0x6EAA2C); the save is issued on the
// next world tick exactly like the periodic autosave (the engine's own tick
// execute performs saveGame, the standard finalizer writes the passport);
// the original quit callback is re-issued from the tick once the save
// settles (or after a 20 s timeout). shutDown itself only logs now.
// 0.7.9-savequit: traces/step6_078_stack.txt - the stacks proved two things.
// (1) The process does NOT run the game dir's kenshi_x64.exe (1.0.68): the
// RE_Kenshi loader runs RE_Kenshi\Kenshi_x64.exe ("Kenshi 1.0.65 - x64
// (Newland)", an incremental-link build whose calls go through jmp
// thunks), so every earlier "static analysis of the exe" looked at the
// wrong file (0x6EAA2C "mid-instruction" etc. were artefacts). (2) shutDown
// is NOT called from a MyGUI dispatch: it runs from CRT atexit after
// main() returns. Real chain: Esc-menu Quit -> pause-menu confirmExit
// ("Are you sure you want to exit?") -> "Yes" -> pause-menu onExitConfirmed
// (int id 2) sets the engine quit flag -> the next Ogre frame callback tears
// the world down (SaveFileSystem::cleanup full=1 included) -> main()
// returns -> atexit -> shutDown -> clearGUI. Hook 18 = onExitConfirmed at
// raw RVA 0x913050 (verified in memory against the analysed binary: PE
// TimeDateStamp, SizeOfImage and three byte signatures): with an active run
// the CONFIRMED quit is consumed, the QuitPhase machine saves on the world
// tick, waits for the passport and re-issues the original - the engine
// then quits exactly like vanilla on its next frame.
#define KENSHI_IRONMAN_VERSION_STRING "0.8.1-permadeath"
// 0.8.1-permadeath: REAL slot quarantine (owner confirmation 2026-12-13
// after the dry-run PASS, traces/step7_080_dead.txt / step7_080_reload.txt):
// c_quarantineDryRun = false. Two fixes from that trace: (1) the death
// confirmation landed INSIDE an in-flight periodic autosave (+68.813 s,
// SaveFileSystem idle only at +68.844 s) - the rename is now armed in
// enterDead() and performed by runPendingQuarantine() on the first idle tick
// (30 s timeout, GetLastError logged); (2) a taken _dead_<slot> name gets
// -2, -3, ... instead of skipping the quarantine forever. The sensor's
// confirmation line no longer says "no action until Step 7".
// 0.8.0-permadeath: Step 7 (owner design 2026-12-13, canonical Kenshi
// permadeath - NO kick to the main menu, the camera stays in the world).
// death_sensor isSquadDead (3-poll debounce) -> gate STATE_DEAD: registry
// mark DEAD, slot quarantine (R7 lock-validated, dry_run default, rename to
// _dead_<slot>), ALL saving blocked while dead (incl. the Save & Quit exit
// save and the passport finalizer so a late ALIVE write cannot resurrect
// the run), modal "run over" box; a later Load/Continue of the slot reads
// BLOCK_DEAD. Pause-menu New Game exits the dead run into a fresh one.
// 0.7.10-savequit (owner decision, 2026-12-12): the exit save now runs
// PAUSED (the vanilla pause-menu save state) - the world no longer runs
// unattended for the save duration. The 0.7.5/0.7.6 unpause machinery is
// removed as dead code; the paused state itself was never the 0.7.4/0.7.5
// fault (the real cause was saving at shutDown). In-game: 0.7.9 PASS
// (traces/step6_079_quit.txt / step6_079_load.txt).
// 0.7.8-quitdiag: traces/step6_077_quit.txt - the 0.7.7 raw hook of
// 0x6EAA2C NEVER fired, yet shutDown still logged callerRVA=0x6eaa2c.
// Static analysis of kenshi_x64.exe proved: the bytes at RVA 0x6EAA2C are
// MID-INSTRUCTION (a je crosses the boundary - 0x6EAA2C is a RETURN
// address, not an entry), 0x82AC1D (cleanup "caller") lands on int3
// padding, and the exe contains NO reference to shutDown 0x6EA160 at all
// (no E8, no rip-relative, no absolute pointer) - the real quit-path
// callers are OTHER MODULES (RE_Kenshi/KenshiExtender/CRT) and
// "ret - exe base" printed plausible garbage. Fixes: the dangerous
// mid-instruction hook is REMOVED (it had patched a live cmp, never
// executed by luck); every quit-path hook (exitGame/cleanup/clearGUI/
// shutDown) now dumps a 16-frame stack via CaptureStackBackTrace with
// per-frame module basename + module offset, so the next run reveals the
// true engine quit handler to hook. The QuitPhase tick machine stays,
// unarmed until the entry is known.

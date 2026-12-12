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
#define KENSHI_IRONMAN_VERSION_STRING "0.6.0-autosave"

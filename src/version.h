#pragma once

// Plugin version reported to the RE_Kenshi log at startup.
// 0.4.0-gate: Step 3 (D16/D17) - ironman_passport (RunID / slot / atomic
// ironman.lock + registry writes) and the ironman_gate session state machine
// with the 11 permanent hooks moved from the tracer (+ showImport);
// in-session manual save/load/import blocked, autosaves redirected into the
// 0.4.1-gate: Step 3 fixes from traces/step3_gate{,2}.txt - NEWGAME from the
// pause menu (IN_SESSION) allowed with a session reset, intro HUD message
// deferred ~3.5 s past the location banner.
#define KENSHI_IRONMAN_VERSION_STRING "0.4.1-gate"

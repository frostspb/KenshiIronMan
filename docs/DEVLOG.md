# KenshiIronMan — Development Log

Committed technical journal: one section per closed plan step, appended, never rewritten.
The living plan (`PLAN.md`, local only, gitignored) stays the working document; this file keeps
the durable engineering record — environment findings, solved problems and engine-reversing results.

## Step 0 — Skeleton and build (2026-12-09..10)

**Goal.** Prove three things before writing any game logic: the VC++ 2010 x64 toolchain builds a
DLL, the KenshiLib SDK links against the installed loader, and the RE_Kenshi loader contract works
(it calls `startPlugin()`).

**Toolchain.** Visual C++ 2010 x64 (`cl` 16.00 RTM) with the Windows SDK 7.1, driven by CMake preset
`ninja-v100`. Rationale: 100 % ABI compatibility with Kenshi and KenshiLib — VS2010 STL layout, e.g.
`sizeof(std::string) == 0x28`. Configure runs from the SDK environment
(`SetEnv.cmd /x64 /release`), then `cmake --preset ninja-v100` + `cmake --build --preset ninja-v100`.
The VS generator presets (`-T v100`, `Windows7.1SDK`) were dropped: VS2022 MSBuild ships no redirect
stubs for either toolset, so the SDK environment + Ninja is the only working route.

**SDK facts.** `KenshiLib.lib` is a pure import library (9824 import objects, all bound to
`KenshiLib.dll`). The installed `KenshiLib.dll` 0.5.0 exports all 9824 imported symbols (plus 307
more), verified by comparing `dumpbin /exports` against the lib's import names — so there is no index
coupling through the `.lib`: game-function stubs live inside the DLL (`FUNC_BEGIN`..`FUNC_END`) and
RVAs are resolved at runtime from `RE_Kenshi\RVAs\Steam_1.0.65.br`. The game binary is 1.0.68 but
the 1.0.65 RVA table applies (RE_Kenshi reports `1.0.65 Steam`). Boost 1.60 is used from the
prebuilt static vc100 libs shipped in `refs/` — no Boost build required.

**Packaging.** `<Kenshi>\mods\KenshiIronMan\` with `KenshiIronMan.dll`, a 46-byte `.mod` template and
`RE_Kenshi.json` listing the plugin. The DLL must export `?startPlugin@@YAXXZ` and must be built with
`/GL` (whole-program optimization): without it a member-function pointer collapses to a local thunk
and `GetRealAddress` asserts.

**Solved problems.**

- `VC\include` missing from the VC10 install → headers supplied by the owner before the first build.
- `cmd /c "SetEnv.cmd ... && set PATH=...;%PATH% && cmake"` → `%PATH%` is expanded before `SetEnv.cmd`
  runs, so the compiler was lost; PATH must be set in the parent process instead.
- `/W4` plus SDK headers → C4100 / C4127 / C4482 / C4481 / C4512 / C4091 / C4005 spam; fixed with
  `#pragma warning(push/disable/pop)` around SDK includes.
- `LNK2001 boost::system::system_category` → besides `libboost_thread` also link `libboost_system`
  and `libboost_chrono`.
- Game died at launch with no log line at all → `Microsoft.VCRedist.2010.x64` was missing: both the
  game and the plugin need `msvcr100.dll` / `msvcp100.dll`. Check the VC++ 2010 redist first on any
  silent launcher failure.

**Result.** `KenshiIronMan.dll` (x64, zero warnings, imports `KenshiLib.dll` + MSVCR100/MSVCP100,
exports `startPlugin`), installed and loaded. Gate passed 2026-12-10 00:12 — `RE_Kenshi_log.txt`
contains `KenshiIronMan 0.1.0-dev loaded. Kenshi version: 1.0.65 Steam`. Commit `d3cfc5a`.

## Step 1 — Tracer (2026-12-10)

**Goal.** Log-only hooks: learn the real call chains before intercepting anything. Nothing is
blocked, nothing is redirected; every detour calls the original exactly once.

**Design.** 31 hooks in 29 rows (A1–D3) installed through `KenshiLib::AddHook` +
`KenshiLib::GetRealAddress`. Detours are free functions with an explicit `this` first argument (x64:
`this` travels in RCX); overloads are disambiguated with `static_cast` before `GetRealAddress`;
virtual functions are hooked through their `_NV_` twins. Every line carries
`[+seconds] tid=<n> callerRVA=0x…`; caller names are resolved offline against
`RE_Kenshi\RVAs\Steam_1.0.65.br` (RVAs wider than 32 bits = a MyGUI caller, other module). A state
snapshot prints every 5 s under an SEH guard (`__try`/`__except` — an access violation becomes a log
line, not a crash): title screen pointer, `isLoading()`/`isPaused()`, `ou->initialized`,
`gameResetting`, SaveManager `signal`/`name`/`location`, SaveFileSystem `busy()`/`state`, roster
total/alive/KO/dead. One-time dumps: InputHandler `commands`/`map`/`keyNameMap`, save-manager paths,
`currentGame`, the `SaveInfo` list. The pulse comes from D2 `KingOfRenderThread::mainloop` and D3
`GameWorld::_NV_mainLoop_GPUSensitiveStuff`. Mutex = `boost::mutex`, because the VC10 STL has no
`std::mutex` and `boost::thread` is already linked.

**Key discovery.** The SDK's `// private RVA = ...` access specifiers are decompiler comments only —
every method is physically public, so `GetRealAddress(&Class::method)` works directly for
`SaveManager::saveGame/loadGame`, `TitleScreen::{loadGame,continueGame,exitGame}` and
`GameWorld::loadAllPlatoons`. The planned explicit-instantiation access trick and the base+RVA
fallback were never needed; `src/private_access.h` was dropped, and the successful `/W4` build is
the proof.

**Build fixes.** `PerfTimer.h` (pulled in via `Character.h`) calls Wide Win32 APIs with `L""` →
`UNICODE`/`_UNICODE` must be defined, else C2664. `DebugLog`/`ErrorLog` are free functions — no
`KenshiLib::` qualification. Warning suppress list extended to
`4100 4127 4482 4481 4512 4091 4005`. The `deploy` target needs `-DKENSHI_DIR` at configure time
(now cached).

**Result.** `0.2.0-trace`, 0 warnings at `/W4`, deployed into the mod folder (SHA256-verified),
scenario run in four traces. Gate passed: the call-chain table below fixed the hook points for
Steps 2–7.

### Reversing results (Step 1 gate)

| Player action | Observed chain |
|---|---|
| New Game | `SaveManager::newGame(startId)` [MyGUI caller] → `execute` BEFORE signal=4 delay=0 (title tick `0x82ac7e`) → `deleteTitleScreen` ×2 → `_NV_show(0)` → `resetGame` → `PlayerInterface::clearAndReset` → `execute` AFTER signal=0. **No `saveGame`/`loadGame`/`loadAllPlatoons`: a new game writes nothing.** |
| F5 Quick Save | `save("quicksave", autosave=0)` caller `0x787a45` (world tick) → `execute` signal=1 delay=1→0 (`0x7880b6`) → `saveGame(user dir, "quicksave")` `0x47c120` → `execute` AFTER signal=0. |
| Manual Save | `showSave` `0x912289` → `save(<typed name>, 0)` caller `0x47b5c5` → identical protocol to F5; only the call site and slot name differ. |
| Periodic autosave | `updateAutoSave` every frame `0x787fad`; timer hits the -1.0 sentinel → `save("autosaveN", 1)` caller `0x47b964` → `execute` signal=1, **flags=0x1 sticky**, delay=1→0 → `saveGame`. Slots rotate `autosave1 → 2 → 0`. Every F5/manual save also resets the timer. |
| Manual Load (title) | `TitleScreen::loadGame` → `showLoad` `0x914024` → `load(SaveInfo)` caller `0x47cf55` (`LoadSaveWindow::select`) → `execute` signal=2 (title tick) → `deleteTitleScreen` `0x47bf80` → `_NV_show(0)` → `loadGame` `0x47c022` → `resetGame` `0x373e8e` → `clearAndReset` → `loadAllPlatoons` `0x3745f4` → `execute` AFTER signal=0. |
| Continue | `TitleScreen::continueGame` → `load(SaveInfo)` caller `0x913eef`, slot = `currentGame` (here `autosave1`) → same pipeline. |
| F9 Quick Load | `load("quicksave")` caller `0x787aaa` (world tick) → same pipeline, ~100× `removeFromDeathParade` NPC purge during reset. |
| Knock out | No hook fires. Snapshot roster `1/1/0/0 → 1/1/1/0`: `medical.unconcious`=1, `medical.dead`=0, character stays in `playerCharacters` and the update list. KO is poll-only. |
| Kill / death | On a worker thread (tid 34404 vs main 32292): `declareDead` `0x651c6e` → `removeFromDeathParade` `0x623014` (before the add) → `addToDeathParade` `0x623070` → `removeFromUpdateListMain` ×3. Roster → **1/0/0/1: the dead character stays in `playerCharacters`.** |
| Exit to desktop | Only `ForgottenGUI::shutDown` `0x6eaa2c`; `TitleScreen::exitGame` and `_clearAndDestroyGameWorldStuff` never fire. Quit-to-menu still unobserved. |

Key facts carried into Steps 2–7:

1. `SaveManager::execute` is the single operation pipeline for every save / load / new game, and
   `signal` / `name` / `location` / `flags` / `delay` are readable **before** the original runs — the
   natural Ironman gate point.
2. `save()` only arms the request; `execute` (frame tick) does the work synchronously on the main
   thread. `SaveFileSystem::busy()`/`state` is observable for autosaves.
3. All save targets land in the user save dir (`%LOCALAPPDATA%\kenshi\save\`); `localSavePath` is
   never used. **New game writes no save at all** → the `ironman.lock` passport must be created by
   the plugin (R4).
4. Autosave slots rotate `autosave0..2` and `flags=0x1` sticks for the session — every autosave must
   be redirected into the single run slot.
5. Dead characters stay in `playerCharacters`; permadeath (R6) must count `alive == 0`, never
   "roster empty". KO counts as alive.
6. F5 = OIS key 63 (`quicksave`), F9 = key 67 (`quickload`), both bound; `keyNameMap` is empty and
   `InputHandler::sendEvent` is **never** called (0 hits in all runs) — F5/F9 are consumed inside the
   world tick, so blocking must happen in `SaveManager`, never in the input layer.
7. `declareDead` runs on a worker thread → any UI action (kick to main menu) must be marshalled to
   the main tick. The title screen is pulse-dead (70 s, zero pulses/snapshots) → a menu-time guard
   needs its own driver. Exit-to-desktop only passes through `ForgottenGUI::shutDown`; the
   quit-to-menu path still needs a dedicated trace in Step 6.

## Step 2 — Death sensor (0.3.0-sensor / 0.3.1-sensor, 2026-12-11)

Log-only death sensor: no save/load behaviour changed. Version 0.3.1-sensor deployed to the game
(SHA256-verified against the build output).

### Architecture (D14/D15)
- `src/klog.{h,cpp}`: permanent log module; `logf`/`initTiming` moved out of the tracer, line format
  `[+s tid= callerRVA=0x...]` unchanged. Single choke point for the Step 8 `debug_log` switch.
- `src/tick.{h,cpp}`: permanent tick hub owning the ONE detour on
  `GameWorld::_NV_mainLoop_GPUSensitiveStuff` (RVA 0x7877A0); after the original it calls
  `tracer::pulse` (tracer builds only) and `death_sensor::onGameTick()`. The tracer's D3 detour was
  removed - one hook per address, forever.
- `src/death_sensor.{h,cpp}`: 1.5 s polls on the main thread; the whole poll runs under one SEH guard
  (`__try/__except` on access violation -> log + skip, never a crash); classification by direct member
  reads (`medical.dead` / `medical.unconcious`, MedicalSystem embedded at Character+0x458); stale-pointer
  check = vtable pointer inside the `kenshi_x64.exe` image (bounds from the PE header `SizeOfImage`);
  player faction via `PlayerInterface::getFaction()` (0x288FC0) -> `Faction::activePlatoons` (0x208) /
  `unloadedPlatoons` (0x220), `Platoon::_characterCountCurrent` (0xA0) summed as `unloadedMembers`;
  verdict `SQUAD DEAD CONFIRMED` after 3 consecutive polls with `living == 0` and a non-empty roster.
- Public interface for Steps 3-7: `death_sensor::onGameTick()`, `status()` (POD), `isSquadDead()`.

### Bugs found by traces/step2_sensor.txt and fixed in 0.3.1-sensor
1. `living = alive + unloadedMembers` excluded KO -> `DEAD CONFIRMED` fired with two unconscious (living)
   characters; R6 requires KO to count as alive. Fix: `living = alive + ko + unloadedMembers`.
2. Confirmation was allowed with a non-empty platoon list but an EMPTY roster -> false
   `SQUAD DEAD CONFIRMED` at +51 s (roster fills late after newGame while `activePlatoons` is already 1).
   Fix: confirmation requires `total > 0` (Step 7.1 wording: "roster observed non-empty").
3. The one-shot CONFIRMED log was burned by the false positive; the real squad death later logged nothing.
   Fix: the flag resets whenever `living > 0` (one line per death episode).
4. `vtOk` was printed but never assigned (always 0). Fix: assigned from the vtable-in-image check.
5. New: `SENSOR.platoon active[i] id cur orig isDead ptr` detail lines (set-change triggered) for
   diagnosing active platoons without roster rows.

### Engine-reversing results (traces step2_sensor*.txt)
- Dead player characters STAY in `playerCharacters` for 15-141 s (0.3.0) / 4-25 s (0.3.1) and leave the
  roster synchronously with the MAIN-thread `GameWorld::removeFromDeathParade` (callerRVA 0x79902e);
  corpse eating / object destruction happens AFTER the roster removal, so the sensor never saw stale
  pointers (INVALID/FAULTED paths never fired - they remain a safety net).
- `Character::declareDead` fires on a worker thread (tid differs from main) - death state flags in
  `medical` are already set when the next main-thread poll runs.
- `Platoon` counters LEAD the roster: `active[0] cur=5 orig=5` while `total=0` during startup.
- Transient "phantom" platoons (cur=0 orig=0, new id + pointer each time) appear in `activePlatoons`
  on death polls and disappear again; a second real squad created by splitting stays ACTIVE and visible
  in the platoon list but contributes no roster rows of its own beyond the shared roster.
- `Platoon::isDead` becomes 1 while squad members are still KO (alive) - platoon flags/counters must
  never be trusted for the permadeath verdict; only roster states + unloaded member counts count.
- Scenario D (true unload beyond `PLATOON_LOAD_DISTANCE`) was never reproduced: a split squad does not
  unload. The "unloaded squads absent from the roster" hypothesis stays open (open question 6).
- The plugin log file (`RE_Kenshi_log.txt`, copied to traces/) is CP866-encoded.

### Validation (traces/step2_sensor2.txt, 645 s session)
- Startup: no false confirmation with an empty roster (fix 2), verdict OK at total=0.
- KO-only phases: `alive=0 ko=5 -> living=5 verdict=OK` for minutes (fix 1).
- Kill-all: `PENDING` -> `SQUAD DEAD CONFIRMED (living=0 for 3 polls)` exactly once, with total=2 > 0.
- 14/14 `SENSOR.char` lines `vtOk=1`; zero `poll FAULTED` / `invalid` / `roster truncated` /
  `player faction unavailable`; one `paused: gui->isLoading()` pause; poll-line gaps of ~30 s are the
  heartbeat cadence, not stalls.
- Build: zero warnings at /W4 (VC++ 2010 x64, ninja-v100 preset); deploy SHA256-verified.

## Step 3 — Ironman gate and passport (0.4.0-gate / 0.4.1-gate, 2026-12-11)

The save/load pipeline is now gated. New components (`ironman_passport`, `ironman_gate`) plus 11
permanent hooks; the log-only tracer keeps its 20 hooks and listens through them under
`#if KENSHI_IRONMAN_TRACER` (tracer 20 + tick hub 1 + gate 11 = 32 detours, one per address).

### Architecture (D16/D17)
- `src/ironman_passport.{h,cpp}`: pure Win32, no SDK. `RunID` = `CoCreateGuid` formatted by hand with
  `_snprintf_s` — `StringFromGUIDW` is invisible through the VC10 `WIN32_LEAN_AND_MEAN` header chain.
  Slot name `Ironman-YYYYMMDD-HHMMSS` (local time). Every write is atomic: `<path>.tmp` → `WriteFile`
  → `FlushFileBuffers` → `MoveFileExW(MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)`, so a crash
  mid-write can never leave a truncated passport or registry. `ironman.lock` = `key=value` lines
  (`version`/`run_id`/`slot`/`created_utc`); `ironman_registry.dat` in `%LOCALAPPDATA%\RE_Kenshi\` =
  one line per run `run_id|status|slot|created_utc|updated_utc`, upserted on rewrite.
- `src/ironman_gate.{h,cpp}`: state machine `MAIN_MENU → LOADING → IN_SESSION` (`DEAD` reserved for
  Step 7), all state on the main thread, no mutex. Hooks: `SaveManager::{save, load(SaveInfo),
  load(string), saveGame, newGame, import, execute, showSave, showLoad, showImport}` +
  `TitleScreen::_NV_show`; the first ten moved out of `tracer_hooks.cpp` so no address is detoured
  twice. Gate decisions log unconditionally through `klog` (`GATE` / `GATE BLOCK`, prefixed with
  `callerRVA`).
- Rules enforced: in-session manual `save(name,false)` / both `load` / `import` / `showSave` /
  `showLoad` / `showImport` are blocked without calling the original; autosave is redirected into the
  run slot with `saveAuthorized=true`; `execute(SAVEGAME)` without authorization is strictly blocked
  (`signal=0`, `delay=0`, caller logged); `execute` signals 2/3 in-session are blocked. Legacy
  sessions (no `ironman.lock`, D17/Q7) keep vanilla autosaves — pass-through + log, no passport, no
  registry entry, manual save/load still blocked.
- Passport finalisation runs in `ironman_gate::onGameTick()` (tick hub, after the death sensor): wait
  for the slot folder to exist, `SaveFileSystem` not `busy()` and `state != SAVING` (30 s timeout),
  then atomically rewrite `ironman.lock` and the registry line (status `ALIVE`) — idempotent, after
  every completed autosave.
- Session start = `execute` signal 4 anywhere, or signals 2/3 only while `au->titleScreen != 0` at
  the execute **before** point (or the `_NV_show(true)` flag). `LOADING → IN_SESSION` is evaluated
  after **every** execute, because the load pipeline spans two: `load()` arms `delay=1` and the tick
  completes `delay=0`. `death_sensor::reset()` on every session change. HUD via
  `ou->showPlayerAMessage(text,false)`, max one per 1500 ms.
- 0.4.1-gate: `NEWGAME` from the pause menu is allowed — `execute` signal 4 while `IN_SESSION` calls
  `startNewRun` (session reset, new RunID/slot, the old run's passport is left on disk); the intro HUD
  is deferred 3.5 s so it does not collide with the game's location banner.

### Engine-reversing results (traces/step3_gate*.txt)
- The gate model holds: every block leaked **nothing** — zero `saveGame`/`loadGame` lines after any
  `GATE BLOCK` in all three runs, and "execute with `signal == 0` is a no-op" (design risk 2) is
  confirmed empirically.
- Autosave redirect works end to end: `save("autosaveN", 1)` → `orig_save(slot, true)` →
  `saveGame(location, slot)`; 4 autosaves in runs 1-2 all landed in one `Ironman-…` folder, passport
  and registry rewritten each time, and no `autosave0/1/2` folder was touched.
- `SaveManager::saveGame` returns **0 on success** — it is an async submission code, not a failure
  indicator; do not treat 0 as an error.
- Menu-vs-session marker split confirmed: `au->titleScreen` is non-null only at the execute-before
  point of menu starts (New Game / Load / Continue) and null for in-game requests; every in-session
  execute logged `title=0x0 menuFlag=0`. The call site itself does not discriminate — the marker is
  nulled mid-pipeline by `deleteTitleScreen`.
- NEWGAME from the pause menu: `SaveManager::newGame` (MyGUI caller) → one `execute` signal=4 delay=0
  from the world tick `0x7880b6` while `au->titleScreen` is null → synchronous reset (`resetGame` →
  `clearAndReset`, old characters purged via `removeFromDeathParade`). `newGame` mutates
  `sm.name`/`location` before the gate sees `execute` — harmless, the next redirect restores them.
- New Game still writes **no** save: the first passport write happens only after the first completed
  autosave.
- `sm.currentGame` sticks to the *previous* run's slot after `newGame` (the engine never updates it),
  so Continue (`0x913eef`) can target a stale slot — the gate never relies on `currentGame`; flagged
  as a Step 6 watch item.
- Exit-to-desktop (`ForgottenGUI::shutDown`) triggers **no** autosave → rule R3 "autosave on quit"
  needs the Step 6 exit interception.
- Quit-to-menu was never reproduced in Step 3 either: every run ended via quit-to-desktop, no
  `TitleScreen` recreation and no second `_CONSTRUCTOR` after boot.
- The sensor's empty-roster protection survives a session reset (`living=0` with `total=0` →
  `verdict=OK`, no false `DEAD`).
- Tracer noise: `SaveManager::updateAutoSave` logs ~100 lines/s (timer-reset detection) — to be
  level-gated in Step 8.

### Build fixes and deploy
- 0.4.0-gate first build failed with 13 errors: `klog::line` takes `void*`, so a `const void*` detour
  caller is C2664 (use `void* caller = _ReturnAddress()`); helpers must be declared **above** their
  use in the same TU (C3861); `StringFromGUIDW` missing → hand-rolled GUID formatting. Rebuilt clean
  at /W4, deployed SHA256 `8733AF67…6158`, 105 472 B.
- 0.4.1-gate (pause-menu NEWGAME + deferred intro HUD): zero warnings, deployed SHA256
  `C66F528011462AF2B8C41A447A990D81686C745616E22471A0BF830173854679`, 105 984 B.
- CMake: `+ironman_passport.cpp` `+ironman_gate.cpp`, link `ole32`.

## Step 4 — Load gate (0.5.0-loadgate / 0.5.1-loadgate, 2026-12-11)

Rule R5 is now enforced in front of the menu: a Load / Continue / Import request may only proceed when
the target save folder carries a valid `ironman.lock` whose `run_id` is not marked DEAD in
`%LOCALAPPDATA%\RE_Kenshi\ironman_registry.dat`. No new hook addresses were added - the check rides on
the Step 3 save-manager detours (gate 11 + tracer 20 + tick hub 1 = 32, one per address).

### Passport API (0.5.0)
- `ironman_passport` gained `enum RunStatus { RUN_NOT_FOUND, RUN_ALIVE, RUN_DEAD }` plus
  `runStatusByRunId()` / `runStatusBySlot()`.
- The registry is **re-read from disk on every query** - no cached copy, so a hand-edited or externally
  rewritten registry is honoured immediately. One line per run
  `run_id|status|slot|created_utc|updated_utc`; the lookup matches field index 0 (`run_id`) or index 2
  (`slot`). The slot lookup is the tamper check: a registry line that outlives its lock file means the
  passport was deleted by hand.

### Gate design
- `judgeMenuLoad()` classifies the target folder, `checkMenuLoad()` applies the verdict:
  `ALLOW_RUN` (lock present, registry line live), `ALLOW_LEGACY` (no lock, no registry line for that
  slot), `BLOCK_DEAD` (registry status DEAD), `BLOCK_TAMPERED` (lock missing but a registry line exists
  for the slot).
- The check runs **before** the original in the `load(SaveInfo)`, `load(string)` and `import` detours.
  A block means the original is never called, so `execute` signal 2/3 is never armed and the menu simply
  stays up. As defence in depth the same load gate is re-checked in `execute`.
- Lock present but registry line missing = allowed with a warning until the Step 6.3 desync check
  (a run started before the registry existed must stay loadable).
- 0.5.1: the `GATE BLOCK` line printed one fixed reason string for both `BLOCK_DEAD` and
  `BLOCK_TAMPERED` - replaced with a per-verdict `verdictReason()` so the log matches the verdict.

### Owner decisions (2026-12-11)
- Menu feedback is **LOG ONLY** for Step 4 (`GATE BLOCK` lines); a `ForgottenGUI::messageBox` is
  deferred to Step 6.5.
- Tests mark a run DEAD by hand-editing the registry - the real passport writer stays Step 7.
- **Legacy sessions (no active run) are fully vanilla. This supersedes the Step 3 Q7 rule.** Manual
  save / load / import and the pause-menu `showSave` / `showLoad` / `showImport` pass through,
  `execute(SAVEGAME)` authorization (Q3) therefore applies only while a run is active, and the intro HUD
  is suppressed.
- An in-session legacy load (Esc-Load) is vetted and then **adopted** through the shared
  `adoptLoadedSession()` helper - the same path the menu `execute` branch uses. Loading an ironman save
  from a legacy session converts the session into that run.

### Validation (traces/step4_loadgate.txt, step4_loadgate2.txt, step4_loadgate3.txt)
- `BLOCK_DEAD` x9 and `BLOCK_TAMPERED` x6, each click repeated, all blocked with **zero** leaks: one
  `loadGame` line in the whole session, the single allowed legacy load.
- `ALLOW_LEGACY` and `ALLOW_RUN` behave exactly as designed; adoption happens inside the first
  `execute` already (its `delay=0` line prints `run=1`).
- 0.5.1 confirmation run: the legacy session is fully transparent (F5 saves pass, `showLoad` opens with
  no block, no intro HUD), Esc-Load adoption works, and every `GATE BLOCK` line appears only after
  `run=1`.
- No SEH / crash lines in any run.
- Build: zero warnings at /W4, 0.5.1 deployed SHA256 `B46186B3…682`, 113 664 B.

### Reconfirmed and deferred
- `SaveManager::updateAutoSave` log flood (~1 line per 10 ms, 5273 lines in a single run) -> level-gate
  in Step 8; the tracer should log only when the timer actually resets.
- `sm.currentGame` stays stale after `newGame` and after adoption; the gate never reads it.
- Exit-to-desktop triggers no autosave and quit-to-menu is still unobserved -> Step 6 (R3).
- Tracer RVAs wider than 4 GB keep appearing for MyGUI-dispatched callers - known, cosmetic.

## Step 5 — Periodic autosave (0.6.0-autosave, 2026-12-12)

R3's periodic half is now enforced by a plugin-owned timer: the run slot is refreshed at a fixed interval
that is independent of the vanilla autosave settings, while the vanilla timer itself is frozen inside an
Ironman session. No new module and no new addresses - the twelfth hook moved into the gate and the timer
reuses the gate's private session state.

### Vanilla timer frozen
- `SaveManager::updateAutoSave` (0x47B6F0) moved from `tracer_hooks.cpp` into the gate as hook 12
  (gate 12, tracer 19, tick hub 1 = 32 total; one detour per address, D14 kept).
- In an Ironman session the original is **not** called, so the vanilla autosave timer never resets. Because
  `updateAutoSave` fires every frame from the world tick, the freeze is logged exactly once per session via
  the `s_vanillaTimerFrozen` one-shot flag.
- Legacy sessions and the menu keep the vanilla behaviour (D17 / Q7). RE_Kenshi emergency saves are
  unaffected - they arrive through `save(name, true)` and stay redirected into the run slot.

### Own timer (inside `ironman_gate::onGameTick()`)
- Interval = `options->autosavetime` (minutes, clamped 1..60; fallback 10 on an invalid / NaN value or a
  null `options` pointer). `options->autosave` on/off is **ignored** by design - the gate requirement is
  that the slot is refreshed regardless of the vanilla settings.
- Armed in `enterSession()` and re-armed by the completing `execute` tick (delay 1 -> 0) of the previous
  save, like vanilla.
- Fire conditions: `IN_SESSION`, non-empty `runId` + slot, `!s_saveAuthorized` (in-flight semaphore),
  `SaveFileSystem` neither `busy()` nor `SAVING`, and the world not paused (`ou->paused` or
  `gui->isPaused()`).
- Fire = `orig_save(sm, slot, true)` called **directly** (not through the save detour) with
  `s_saveAuthorized` set by us; the timer is disarmed before the call and re-armed only on completion, so
  fires cannot accumulate.
- While paused the elapsed timer simply waits and fires on the first unpaused, idle tick (vanilla
  `pauseAutoSaveTimer` semantics).
- Build clean (zero warnings, /W4, v100 x64); deployed SHA256
  `961C6CDC15144B651EE2AE90629A6916A46A808DBC63F86DF13A63DF96B9CF4C`, 114 176 B.

### Validation (traces/step5_autosave.txt, 373 s session, NEWGAME, run_id `C3507D20-…`)
- **A PASS** - 4 fires at exactly `interval=60s`, each followed by `saveGame` into the single slot
  `Ironman-20261212-134343`, `autosave completed` and an idempotent passport rewrite (lock + registry
  ALIVE). No `autosave0/1/2` writes.
- **B PASS** - exactly one "vanilla autosave timer frozen" line and zero `updateAutoSave` tracer lines:
  the Step 4 log flood is gone.
- **C PASS** - a 128 s Esc pause suppressed the expected ticks and produced a single catch-up fire right
  after unpause (152.9 s after the previous fire - the intended signature, not drift).
- **D PASS** - one manual-save block (F5 "quicksave"), no leaks, no unauthorized `execute(SAVEGAME)`, no
  back-to-back fires.
- **E clean** - 0 SEH / crash lines, sensor verdict `OK` throughout, 14 polls, roster 1/1/0/0.

### Deferred to Step 8
- Add a "periodic autosave deferred (paused/busy)" debug line so scenario C is verifiable directly instead
  of via snapshot arithmetic.
- Echo the effective interval plus the clamp path once at arming time so it can be cross-checked against
  `settings.cfg`.

## Step 6 — Save & Quit (2026-12-12)

**Goal.** Autosave on exit (R3): quitting to Windows from an active ironman run writes the run slot
BEFORE the engine tears the world down, then lets the vanilla exit chain proceed. Plus the supporting
substeps: readable slot name (6.2), salted registry checksums (6.3), roster-gated intro HUD (6.4),
blocked-load feedback via an own MyGUI modal (6.5).

**Root causes of the 0.7.0-0.7.8 dead ends (traces/step6_078_stack.txt).**
1. The process does NOT run the game dir's `kenshi_x64.exe` (1.0.68): under RE_Kenshi it runs
   `RE_Kenshi\Kenshi_x64.exe` ("Kenshi 1.0.65 - x64 (Newland)", PE TimeDateStamp 0x65D604D7,
   SizeOfImage 0x232C000, an incremental-link build whose calls go through 5-byte `jmp` thunks).
   Every earlier "static analysis of the exe" examined the wrong file; the traced caller RVAs were
   correct all along.
2. `ForgottenGUI::shutDown` is a CRT `atexit` handler running AFTER `main()` returned - the save
   pipeline is already destroyed there (any save attempt faults 0xC0000005). A save is only safe
   on a live world tick (the tick runs while paused).
3. The traced stacks (CaptureStackBackTrace, module+offset per frame) revealed the real chain:
   Esc menu Quit -> pause-menu `confirmExit` 0x913730 (messageBox btn 6, "Are you sure you want
   to exit?") -> "Yes" (id 2) -> pause-menu `onExitConfirmed(int)` RVA 0x913050 sets the engine quit
   flag (byte RVA 0x2132408) + HUD "Exiting...." -> the next Ogre frame callback 0x82AAF0 tears the
   world down (waits while `sfs->state > 0`, `SaveFileSystem::cleanup(full=1)` at 0x82AC18) ->
   `main()` returns -> `exit()` -> atexit `shutDown` -> `clearGUI`. Kenshi has NO quit-to-menu:
   every exit goes straight to Windows.

**Design (0.7.9, implemented).** Hook 18 = `onExitConfirmed` at raw RVA 0x913050, verified at install
by `quitConfirmAddress()`: module identity (PE TimeDateStamp + SizeOfImage), `.pdata` function-start
bounds and three in-memory byte signatures; on mismatch -> ErrorLog, Save & Quit disabled, vanilla quit.
Flow with IN_SESSION + run + roster: the confirmation is CONSUMED (engine quit flag stays 0) ->
`QUIT_ARMED` -> on the next world tick the run save is issued (`orig_save(sm, slot, true)` + the
passport finalizer, exactly like the periodic autosave) -> `QUIT_SAVING` (waits for the finalizer,
timeout 45 s > finalize 30 s) -> `QUIT_QUITTING`: guarded re-issue of the original call (or the quit
flag byte written directly as a fallback) -> the engine quits on its next frame like vanilla. Menu
loads, legacy sessions and an empty roster (character creation) pass through to vanilla; repeated
confirmations in flight are consumed.

**0.7.10 (owner decision).** The exit save runs with the game PAUSED (the vanilla pause-menu save
state) - the world must not run unattended during the save. The 0.7.5/0.7.6 unpause machinery
(`GameWorld::userPause(false)` + `getPausePanel()->removeWidgetModal/setVisible`) was removed as
dead code: the 0.9 root-cause analysis proved the 0.7.4/0.7.5 fault was the save running at
`shutDown`, not the paused state itself.

**Substeps.**
- 6.2 Slot name `ensureRunSlotNamed()`: `Ironman-<leader displayName>` fixed at the FIRST save of the
  run, never renamed after. Sanitized to PURE ASCII (UTF-8 -> UTF-16 -> Latin transliteration +
  `[A-Za-z0-9_-]` filter, 24-char cap, timestamp fallback): the engine save slots must be ASCII - a
  CP1251 name is accepted by `saveGame` but the SaveFileSystem worker hangs in SAVING forever and the
  folder is never created (traces/step6_cyrillic_fail.txt).
- 6.3 Registry hardening: 6th field = hex FNV-1a-64(salt + "|" + 5 fields), salt = 64 hex chars in
  `%LOCALAPPDATA%\RE_Kenshi\ironman.salt`. A bad checksum reads as NOT_FOUND; new verdict
  BLOCK_REGISTRY (valid lock + no valid registry record = desync -> blocked). `slotRegistered()`
  closes the lock-deletion laundering hole (salt regeneration cannot re-legitimize a tampered line).
- 6.4 Intro HUD additionally requires the first roster row -> fires only after character creation.
- 6.5 Own modal MyGUI window (Kenshi_WindowCX + Kenshi_TextboxPaintedText + Kenshi_Button1,
  InputManager add/removeWidgetModal) for BLOCK_DEAD / BLOCK_TAMPERED / BLOCK_REGISTRY: the engine
  `ForgottenGUI::messageBox` is a crashing DEBUG stub (btn=0 A/B/C buttons); the engine itself calls
  it with btn=6. Widgets are created/destroyed ONLY on the idle execute tick, never inside a click
  dispatch (0.7.1 crash lesson), and only via `Gui::destroyWidget`.

**Validation (0.7.9 in-game, traces/step6_079_quit.txt + step6_079_load.txt; block scenarios in
traces/step6_final.txt).**
- Quit path PASS: native "saved successfully" HUD, slot folder created with `quick.save` +
  `ironman.lock` during the exit (< 60 s, before the first periodic autosave), clean engine exit,
  no crash, no unsaved-run warning.
- Reload PASS: menu Load of the slot -> `ALLOW_RUN`, session resumed after a full restart.
- Load blocking PASS (earlier run, step6_final.txt): lock deletion -> `BLOCK_TAMPERED`, MyGUI modal
  with an OK button, no `loadGame` call.
- 0.7.10 (paused exit save): code change verified by a clean zero-warning build + deploy only;
  recommend one scenario-A smoke test on the next session.

**Build.** 0.7.10-savequit, zero warnings (/W4, v100 x64), deployed SHA256
`E9B0BD1FE20890A424AD9F3E2F6B50016A1E491437D6F5BDC5592765201A2C95`, 146 944 B.

## Step 7 — Permadeath (0.8.0-permadeath / 0.8.1-permadeath, 2026-12-13)

**Goal.** R6: when every player-faction character is truly dead (KO / coma counts as alive) the run is
marked `DEAD`, its slot is quarantined, nothing can be saved or loaded for it any more, and a later
menu Load is refused with `BLOCK_DEAD`. Owner design (canonical Kenshi): NO kick to the main menu - the
camera stays in the world behind a modal "run over" box and the player quits when ready.

**Architecture.**
- Trigger: `death_sensor::isSquadDead()` (3 consecutive polls with living == 0, 1.5 s poll cadence) is
  checked on the gate tick -> `enterDead()` moves the gate `IN_SESSION -> DEAD`. A legacy session (no
  run id) never reaches it.
- Actions on DEAD, in order: registry mark `DEAD` (atomic upsert, written FIRST so the load is blocked
  whatever happens next) -> arm the slot quarantine (R7) -> HUD line + the modal "run over" box (the
  Step 6.5 `menuMessageBox` window, created on the idle execute tick).
- While DEAD: `hook_save` blocks ALL saves (manual, periodic autosave, RE_Kenshi emergency saves),
  `showSave` / `showLoad` / `showImport` are blocked, `execute` refuses signals 1/2/3 (signal 4 =
  pause-menu New Game is allowed and starts a fresh run with a session reset), `updateAutoSave` stays
  frozen, `Save & Quit` skips the exit save (`QUIT_ARMED` in DEAD goes straight to `QUIT_QUITTING`),
  and the passport finalizer never re-registers ALIVE over DEAD - a save that was in flight when the
  death was confirmed is the run's last.
- A later menu Load / Continue reads `BLOCK_DEAD` through the existing `judgeMenuLoad`: the verdict is
  keyed by the run_id inside `ironman.lock`, so the folder rename does not matter.

**Slot quarantine (`ironman_passport::quarantineSlotFolder`).**
- `<save>\<slot>` -> `<save>\_dead_<slot>` with `MoveFileExW` (same volume = one atomic NTFS rename,
  crash-safe). Result codes: 0 renamed, 1 dry-run, 2 no folder on disk (died before the first save),
  3 refused (lock missing / invalid / foreign run_id), 4 no free `_dead_<slot>` variant, -1 rename
  failed (`GetLastError()` logged). R7: the lock is re-read and must carry THIS run_id.
- 0.8.0 shipped with `dry_run = true`; 0.8.1 switched it off after the owner's dry-run confirmation.
- 0.8.1 hardening, both findings from `traces/step7_080_dead.txt` (plugin-relative times):
  1. **In-flight save race.** The periodic autosave fired at +68.532 s, `SaveManager::saveGame`
     returned at +68.797 s (async submission - the `SaveFileSystem` worker was still writing), the
     sensor confirmed the death at +68.813 s and the 0.8.0 dry-run quarantine ran right there; the
     passport finalizer saw an idle `SaveFileSystem` only at +68.844 s. A real rename issued at that
     moment races the worker (its open handles -> `ERROR_ACCESS_DENIED`, or a half-written corpse).
     Fix: `enterDead()` only ARMS the quarantine (`s_pendingQuarantine` + captured folder / run_id);
     `runPendingQuarantine()` performs it from the tick as soon as `SaveFileSystem` reports neither
     `busy()` nor `state == SAVING` (30 s timeout; the registry mark already blocks the load either
     way). It also clears the dead run's pending passport finalize - otherwise the finalizer's
     `folderExists` probe would miss the renamed folder and report a misleading TIMEOUT 30 s later.
     The pending quarantine survives `resetSession()` (a New Game started from the dead session cannot
     lose a still-waiting rename), and the R7 re-check against the captured run_id keeps it from
     touching a same-named folder of a newer run.
  2. **Taken target name.** With `_dead_<slot>` already present the quarantine returned 4 (SKIPPED)
     forever - a second dead run with the same leader name was never quarantined. The name now gets
     `-2`, `-3`, ... (up to 999 variants).
- The sensor's confirmation line no longer says "no action until Step 7".

**Validation (0.8.0 dry-run, traces/step7_080_dead.txt, 592 lines / 111 s).**
- 10.5 s: menu Load `Ironman-Hiroto` -> `ALLOW_RUN`. 29.8 s: F5 -> `GATE BLOCK: manual
  save(name="quicksave") blocked in session`.
- 52.4 .. 55.4 s: squad down, up, down again - `SENSOR: poll ... ko=1 ... living=1 verdict=OK`
  (KO counts as alive, scenario F). 70.4 s: `SENSOR.event ... KO -> DEAD`,
  `living=0 verdict=PENDING`.
- 73.2 .. 73.5 s: periodic autosave (interval 60 s) -> `saveGame -> ...\Ironman-Hiroto` ->
  `autosave completed ... passport write pending`.
- 73.47 s: `SENSOR: SQUAD DEAD CONFIRMED (living=0 for 3 polls)` -> `GATE PERMADEATH: state
  IN_SESSION -> DEAD` -> `registry mark DEAD written` -> `slot quarantine: dry-run: folder would be
  quarantined (dry_run=1 ...)` (scenario A).
- 73.51 s: `GATE: menu box shown: "Your squad has fallen. ..."` (world tick = deferred) and
  `GATE: finalize skipped: run is DEAD (lock untouched, status stays DEAD)`; 84.2 s: `menu box
  closed by the player`.
- 89.0 s / 90.5 s: pause-menu Load / Save -> `GATE BLOCK: showLoad / showSave blocked in session`
  (scenario B, menu half).
- 94.6 s: pause-menu New Game -> `execute: state=DEAD signal=4` -> `NEWGAME (from pause menu, session
  reset): new run started run_id=A0547A1D-...` (scenario E).
- 110.9 .. 111.2 s: quit from the NEW run: regular Save & Quit (`Ironman-Arh`, passport written,
  `re-issuing the quit confirmation`), clean exit. No SEH / access violation in the whole run.

**Validation (0.8.0, traces/step7_080_reload.txt, 214 lines).** Restart -> menu Load
`Ironman-Hiroto` -> `GATE BLOCK: menu load via load(SaveInfo) slot="Ironman-Hiroto" blocked:
verdict=BLOCK_DEAD (run is DEAD in the registry)` -> `menu box shown: "This Ironman run is dead and
cannot be loaded."` -> box closed -> `TitleScreen::exitGame` -> clean exit; no `loadGame` (scenario D).

**Not exercised by the 0.8.0 runs -> 0.8.1 owner smoke.** The real rename itself (`slot quarantine:
RENAMED (... target="...\_dead_<slot>")` + the folder on disk, then its reload = `BLOCK_DEAD`),
quitting directly from DEAD (scenario C: no exit save, `Save & Quit: run is DEAD - skipping the exit
save`) and F5 while DEAD (`GATE BLOCK: save(...) blocked: run is DEAD`).

**Engine notes from the traces.**
- `SaveManager::saveGame` returning 0 is only the async submission: on a tiny world the
  `SaveFileSystem` worker stayed busy for roughly 300 ms more. `busy()` / `state == SAVING` is the
  only reliable "save finished" signal.
- After a blocked menu load the engine rebuilds its menu GUI: `MyGUIEngine_x64: Game loading...` is
  printed, `ForgottenGUI::restart` follows 2-4 s later; the menu stays usable (same sequence in
  `traces/step6_final.txt` - pre-existing).
- After New Game from a dead session `SaveManager::currentGame` still names the old slot until the
  first save of the new run (harmless: every save is redirected to the new run's slot).
- RE_Kenshi's `Error ... Could not initialize UI` line appears once per start in 30 trace files
  (loader noise, the main menu loads anyway).
- Log vocabulary of the modal box: `GATE: menu box shown` / `menu box closed by the player`.

**Build.** 0.8.1-permadeath, zero warnings (/W4, v100 x64), deployed SHA256
`70816D6B0D4BA15E09FF3893E21C1BED104C1CC7F6D3C5C243AC1A263032E501`, 152 064 B (2026-12-13).

In-game smoke PASS 2026-12-13 (owner): `traces/step7_081_dead.txt` - autosave before death, SQUAD DEAD
after 3 polls, registry mark DEAD, real quarantine rename to `_dead_Ironman-Faamin` (disk cross-checked:
old folder gone), "run over" modal, F5/quickload blocked while DEAD, quit from DEAD with no exit save
(quit passes through vanilla, `phase=0` straight to cleanup/shutDown); `traces/step7_081_reload.txt` -
restart, menu Load of `_dead_Ironman-Faamin` blocked with BLOCK_DEAD + modal box, clean shutdown. Step 7
closed. Follow-ups for Step 8: echo the quarantine result code and the run_id in the BLOCK_DEAD verdict
log line.

## Step 8 — Polish and v1.0.0 release (1.0.0, 2026-12-13)

**Scope.** 8.1a source restructure (`src/core`, `src/ironman`, `src/tracer`, pure-logic extraction into
`slot_name` / `ironman_passport_internal.h`), 8.1b unit tests (54 checks, CTest target `ironman_tests`),
8.2 plugin split (`ironman_gate.cpp` -> gate + `gate_quit` + `gate_ui` + `ironman_gate_internal.h`,
Step-6 diagnostics and 4 discovery hooks removed: gate detours 18 -> 14) and 8.3 documentation
(`README.md` + `README_RUS.md`, identical structure). Two 8.1 deliverables were left OUT of v1.0.0 by
owner decision: the config file (slot name / autosave interval / `dry_run` / `debug_log`) and the checksum
inside `ironman.lock`. The registry checksum (6.3, salted FNV-1a-64 over the five fields + `slotRegistered`)
is in and enforced. **v1.0.0 = 1.0.0-rc1 code with the version string bumped** in `src/version.h` and
`PROJECT(VERSION)` in `CMakeLists.txt`.

**Final manual regression (2026-12-13, `traces/step8_rc1_quit.txt`, `step8_rc1_regress.txt`,
`step8_rc1_reload.txt`). PASS.**

- New game + welcome HUD: intro line appears only after character creation (6.4 gate holds).
- Save & Quit from the pause-menu quit: exit save lands in `Ironman-<leader>`, passport + registry
  rewritten, then a clean engine exit - no unsaved-run warning.
- 5-character regression run: repeated squad splits, knockouts and slavery captures produced **no false
  DEAD** (KO / captured / unloaded members all count as alive, R6); exactly **one**
  `SQUAD DEAD CONFIRMED` fired, after all five characters died far apart from each other.
- Real quarantine: the slot folder was renamed to `_dead_<slot>` (no dry run), the "run over" modal
  appeared, `showSave` / `showLoad` and quick save were blocked while DEAD.
- Restart -> menu Load of the quarantined slot -> `BLOCK_DEAD` + modal, no `loadGame` call.
- Zero plugin errors in all three runs; no SEH / access violation lines.

**Known cosmetic notes (accepted for v1.0.0).**

- The startup line `ironman gate: all 18 hooks installed` in `src/core/plugin.cpp` is a stale literal:
  the gate installs 14 detours today (the tick hub and the tracer report on their own lines).
- The three traces do not cover an `ALLOW_RUN` reload (a live run reloaded from the menu) or F9 while
  DEAD; F5, pause-menu Save/Load, Save & Quit, quarantine and the dead-slot reload are covered.
- Follow-ups from 8.1 stay open by design: the "deferred (paused/busy)" timer line, the interval echo and
  level-gating the verbose per-poll sensor / tracer lines.

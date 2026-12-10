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

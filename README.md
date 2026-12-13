# KenshiIronMan

A C++ plugin for **Kenshi** that adds a strict Ironman mode - on by default, opt-out per run through the **Ironman
Mode** checkbox: one save per playthrough, no save-scumming, autosave on a timer and
on quit, and permadeath with a quarantined save slot. Untick the checkbox to play a plain vanilla
session. It is loaded by **RE_Kenshi** and built on the **KenshiLib** SDK (Kenshi 1.0.65, Steam / GOG, x64).

Version **1.1.0**.

## What it does

- One save slot per run (`Ironman-<leader name>`), overwritten in place - manual saves and the
  F5 / F9 quick save / quick load are blocked during play.
- Periodic autosave (interval from the game's own autosave setting, clamped to 1..60 minutes) and a
  **Save & Quit** exit save when you quit through the Esc menu.
- Every run carries a passport file `ironman.lock` inside its save folder and a line in
  `%LOCALAPPDATA%\RE_Kenshi\ironman_registry.dat`, keyed by a unique `RunID`.
- Permadeath: when every player-faction character is truly dead the run is marked `DEAD`, its slot
  folder is renamed to `_dead_<slot>` and it can never be loaded again.
- Legacy saves (no `ironman.lock`) stay completely vanilla.

New in 1.1.0: the New Game scenario screen ("Choose your beginning") carries an **Ironman Mode**
checkbox, ticked by default. Leave it ticked to start a run under the rules below; untick it and the
Begin button starts a plain vanilla session instead - no passport, no rules, manual Save / Load and
F5 / F9 work exactly as without the plugin. The choice is read when Begin is pressed and applies to
new games started from the main menu and from the pause menu alike. Existing Ironman runs always load
under the Ironman rules regardless of the checkbox.

## Ironman rules enforced

1. Enabled per run via the **Ironman Mode** checkbox on the New Game scenario screen (default ON);
   unticked, the Begin button starts a vanilla session - no passport, and manual Save / Load and
   F5 / F9 work as without the plugin. The rules below apply to Ironman runs only.
2. One save per playthrough; the slot is written in place.
3. While a run is active, manual Save / Load, Import and QuickSave / QuickLoad (F5 / F9) are blocked.
4. Autosave runs on a periodic timer and on quit (Save & Quit).
5. A new run gets a passport (`ironman.lock`, unique `RunID`) and a registry entry.
6. Loading is refused when the passport is missing / tampered with or the `RunID` is marked `DEAD`.
7. Permadeath: knockout, coma and unloaded squad members count as alive; when the living count reaches
   zero the run is dead - all saving stops, the slot is quarantined as `_dead_<slot>` and blocked on load.
8. Only the folder with a valid `ironman.lock` of the current session is ever touched; the quarantine is
   a rename, nothing is deleted.

## Requirements

- Kenshi **1.0.65** (Steam or GOG), 64-bit.
- **RE_Kenshi** loader 0.3.5 (or newer) installed into the Kenshi directory (it also brings `KenshiLib.dll`).
- **Microsoft Visual C++ 2010 x64 Redistributable** - both the plugin and KenshiLib need
  `msvcr100.dll` / `msvcp100.dll`. A missing redistributable kills the game at launch with no log line.

## Installation

Download the archive from the [Nexus Mods page](https://www.nexusmods.com/kenshi/mods/2336) or the
[GitHub Releases](https://github.com/frostspb/KenshiIronMan/releases) page. Both Vortex / Mod Organizer 2
and manual installation are supported: pick the `ModManager` archive for a mod manager, `Manual` otherwise.

1. Install the RE_Kenshi loader into the Kenshi directory and start the game once to confirm it loads.
2. Copy `KenshiIronMan.dll` into `<Kenshi>\mods\KenshiIronMan\`, next to the shipped
   `KenshiIronMan.mod` and `RE_Kenshi.json` (both live in `mod/` in this repository).
3. Make sure the Visual C++ 2010 x64 Redistributable is installed.
4. Start Kenshi and check `<Kenshi>\RE_Kenshi_log.txt` for
   `KenshiIronMan 1.1.0 loaded. Kenshi version: 1.0.65 Steam`.
5. On the New Game screen the "Ironman Mode" checkbox is ticked by default: with it ticked the
   Ironman rules apply to the new run, untick it for a plain vanilla game.

## Files and logs

- `<Kenshi>\RE_Kenshi_log.txt` - loader and plugin log (one line per gate decision).
- `%LOCALAPPDATA%\kenshi\save\<slot>\` - the run save; contains `ironman.lock` and `quick.save`.
- `%LOCALAPPDATA%\kenshi\save\_dead_<slot>\` - a quarantined (dead) run; refused on load.
- `%LOCALAPPDATA%\RE_Kenshi\ironman_registry.dat` - one line per run with its `RunID` and status;
  `%LOCALAPPDATA%\RE_Kenshi\ironman.salt` holds the checksum salt next to it.

## Notes and limitations

- Enforcement only happens on Kenshi 1.0.65: on an unknown binary the plugin logs an error and installs
  no hooks rather than risk a wrong address table.
- Kenshi has no quit-to-menu, so Save & Quit writes the run save and then exits to Windows.
- A session loaded from a legacy save (no passport) behaves exactly like vanilla - no autosave
  redirection, no permadeath, no HUD.
- There is no mod config file in 1.1.0: the autosave interval is read from the game's own settings.
- The "Ironman Mode" checkbox resets to ON every time the New Game window is opened.
- Existing Ironman runs (saves with an `ironman.lock`) always load under the Ironman rules, whatever
  the checkbox says.

## For developers

### Architecture

- `src/core/` - `dllmain.cpp`, `plugin.cpp` (the `startPlugin()` entry point), `klog.{h,cpp}`
  (single logging choke point), `tick.{h,cpp}` (the one per-frame detour on
  `GameWorld::_NV_mainLoop_GPUSensitiveStuff`), `hook_install.{h,cpp}`, `game_text.h`.
- `src/ironman/` - `ironman_gate.cpp` (session state machine
  `MAIN_MENU -> LOADING -> IN_SESSION -> DEAD` plus the save / load detours),
  `gate_quit.{h,cpp}` (the Save & Quit machine, the `ForgottenGUI::shutDown` hook and the raw-address
  `onExitConfirmed` hook at RVA `0x913050`, verified against the PE header at install),
  `gate_ui.{h,cpp}` (own MyGUI modal boxes, plus the "Ironman Mode" checkbox widgets and the New Game
  panel layout), `newgame_mode.{h,cpp}` (the pure, unit-tested Ironman Mode request state),
  `ironman_passport.{h,cpp}` (lock / registry / quarantine,
  pure Win32), `death_sensor.{h,cpp}`, `slot_name.{h,cpp}`, `ironman_gate_internal.h`.
- `src/tracer/` - the Step 1 log-only tracer. It is permanent source and is compiled out in release
  builds with `-DKENSHI_IRONMAN_TRACER=OFF`.
- `tests/test_main.cpp` - hand-rolled `CHECK` harness (no gtest / catch), built as the `ironman_tests`
  target and registered with CTest; it links the same translation units as the plugin
  (`slot_name.cpp`, `ironman_passport.cpp`, `newgame_mode.cpp`). 61 checks.

### Building from source

The compiler must be **Visual C++ 2010 x64** (`cl` 16.00) with the Windows SDK 7.1 - this is a hard
ABI requirement (VS2010 STL layout, e.g. `sizeof(std::string) == 0x28`), and CMake aborts if
`MSVC_VERSION != 1600`. CMake and Ninja can come from a normal VS2022 install.

1. Put VS2022's CMake and Ninja directories on `PATH` (parent shell, not inside a `cmd /c` string).
2. Import the VC10 environment, then configure and build:

```bat
call "C:\Program Files\Microsoft SDKs\Windows\v7.1\Bin\SetEnv.cmd" /x64 /release
cmake --preset ninja-v100
cmake --build --preset ninja-v100
```

3. Optional install into the game (close Kenshi first):

```bat
cmake --preset ninja-v100 -DKENSHI_DIR=e:/SteamLibrary/steamapps/common/Kenshi
cmake --build --preset ninja-v100 --target deploy
```

`KENSHI_IRONMAN_TRACER` (default `ON`) toggles the tracer; release builds use `OFF`. The build must be
clean at `/W4`; `/WX` is available as `-DKENSHI_IRONMAN_WARNINGS_AS_ERRORS=ON`.

The published binaries are built without the tracer, in a separate build directory:

```bat
cmake -S . -B build/ninja-v100-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DKENSHI_IRONMAN_TRACER=OFF
cmake --build build\ninja-v100-release
```

Run this inside the same `SetEnv.cmd /x64 /release` environment; the Step 1 tracer is compiled out of
these builds.

### Tests

```bat
cmake --build --preset ninja-v100 --target ironman_tests
ctest --test-dir build
```

The suite covers the pure logic only (FNV-1a-64 reference vectors, leader-name transliteration and the
24-character cap, registry / lock parsing, quarantine naming including the 999-variant exhaustion);
in-game behaviour is verified manually against the traces in `traces/`.

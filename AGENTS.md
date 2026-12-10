# Project Rules: RE_Kenshi Ironman Plugin (C++)

## Tech Stack & Build
- **Language:** **MSVC v100 (Visual C++ 2010 x64 compiler) — C++0x subset only**, targeting **Windows x64** (matching Kenshi's architecture). Mandatory for 100% ABI compatibility with Kenshi and KenshiLib (VS2010 STL layout, e.g. `sizeof(std::string) == 0x28`); never build with a newer Platform Toolset. Not available: `override`/`final`, `= delete`/`= default`, type aliases (`using T = ...`), `std::make_unique`, `std::filesystem`, `constexpr`. Available: `auto`, lambdas, `nullptr`, `enum class`, range-based `for`, `std::unique_ptr`/`std::shared_ptr`.
- **Build System:** CMake / MSVC (`ninja-v100` preset). Delegate build execution to the `general` subagent after modifying `.cpp`/`.h` files to verify zero compiler errors or warnings.
- **Portability:** Compile portable Windows x64 binaries without CPU-specific instruction flags (`/arch:AVX2`, etc.) so the plugin runs reliably on any hardware capable of running Kenshi.

## Reference Repositories (`refs/`) Exploration Policy
- The `refs/` directory contains third-party open-source Kenshi modding repositories (`KenshiLib`, plugin examples) for API discovery only. **Never modify files inside `refs/` and never commit `refs/` to Git.**
- **No Direct `refs/` Access:** NEVER read, search, or list `refs/` directly in the main session—100% of `refs/` inspection MUST be delegated to `explore` (following the 3-tier cascade).
- **Subagent Search Strategy:** Instruct `explore` to use targeted searches (`Get-ChildItem` / `grep` for specific keywords like `save`, `load`, `quicksave`, `autosave`, `SaveManager`, `GameWorld`, `Character`, `isDead`, `faction`, `plugin`, `hook`) and read only specific line ranges (50–100 lines around matches).
- **Cache Findings:** Immediately save discovered headers, class names, hook entry points, and function signatures into the `project` memory block.

## Step Closure & DEVLOG

- **DEVLOG update per closed step:** after every closed plan step (gate checked in `PLAN.md`),
  and before the milestone commit, delegate an update of `docs/DEVLOG.md` to the `general`
  subagent. It must record the step's technical findings, solved problems and engine-reversing
  results (API behaviour, offsets, call chains) in English. DEVLOG is committed to Git;
  `PLAN.md` stays local/gitignored.
- **Tracer sources are permanent:** never delete `src/tracer*`. Release builds compile the
  tracer out via `KENSHI_IRONMAN_TRACER=OFF` and use a lightweight config-file `debug_log`
  switch (Step 8) instead.

## Engineering & Safety Standards
- **Memory Management:** Strictly use RAII and smart pointers (`std::unique_ptr`, `std::shared_ptr`); avoid raw `new`/`delete` and memory leaks inside the game process.
- **Hooking & Game Memory:**
  - Use `KenshiLib::AddHook` and `RE_Kenshi` extension points exclusively (never MinHook/Detours, which conflict with `KenshiLib`).
  - Validate pointers before dereferencing game structures to prevent client crashes.
  - Document all AOB patterns and memory offsets with comments specifying the target game version.
- **Save Integrity:** Ensure save/load interception and manual-save blocking are atomic so an unexpected crash never corrupts the player's Ironman save file.

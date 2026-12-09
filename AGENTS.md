# Project Rules: RE_Kenshi Ironman Plugin (C++)

## Tech Stack & Build
- **Language:** **MSVC v100 (Visual C++ 2010 x64 compiler) — C++0x subset only**, targeting **Windows x64** (matching Kenshi's architecture). Mandatory for 100% ABI compatibility with Kenshi and KenshiLib (VS2010 STL layout, e.g. `sizeof(std::string) == 0x28`); never build with a newer Platform Toolset. Not available: `override`/`final`, `= delete`/`= default`, type aliases (`using T = ...`), `std::make_unique`, `std::filesystem`, `constexpr`. Available: `auto`, lambdas, `nullptr`, `enum class`, range-based `for`, `std::unique_ptr`/`std::shared_ptr`.
- **Build System:** CMake / MSVC. Run the build via terminal after modifying `.cpp`/`.h` files to verify zero compiler errors or warnings.
- **Portability:** Compile portable Windows x64 binaries without CPU-specific instruction flags (`/arch:AVX2`, etc.) so the plugin runs reliably on any hardware capable of running Kenshi.

## Reference Repositories (`refs/`) Exploration Policy
- The `refs/` directory contains third-party open-source Kenshi modding repositories (`KenshiLib`, plugin examples) for API discovery only. **Never modify files inside `refs/` and never commit `refs/` to Git.**
- **Token-Saving Search Strategy:** Never read entire directories or large header files sequentially. Always:
  1. List directory trees (`glob`) to locate relevant modules.
  2. Use built-in `grep` for specific keywords (`save`, `load`, `quicksave`, `autosave`, `SaveManager`, `GameWorld`, `Character`, `isDead`, `faction`, `plugin`, `hook`).
  3. Read only specific line ranges (50–100 lines around matches) via `offset` and `limit`.
- **Cache Findings:** Immediately save discovered headers, class names, hook entry points, and function signatures into the `project` memory block.

## Engineering & Safety Standards
- **Memory Management:** Strictly use RAII and smart pointers (`std::unique_ptr`, `std::shared_ptr`); avoid raw `new`/`delete` and memory leaks inside the game process.
- **Hooking & Game Memory:**
  - Use RE_Kenshi extension points/API where available, or MinHook/Detours for low-level function hooking.
  - Validate pointers before dereferencing game structures to prevent client crashes.
  - Document all AOB patterns and memory offsets with comments specifying the target game version.
- **Save Integrity:** Ensure save/load interception and manual-save blocking are atomic so an unexpected crash never corrupts the player's Ironman save file.

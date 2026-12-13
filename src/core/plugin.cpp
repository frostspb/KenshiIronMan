// KenshiIronMan: Ironman mode plugin for Kenshi (RE_Kenshi loader + KenshiLib SDK).
//
// Step 0 scope: prove the toolchain, the SDK link and the loader contract
// (RE_Kenshi calls startPlugin() when the mod is enabled). No game state is touched here.
// Third-party headers (KenshiLib, MyGUI) are not warning-free at /W4:
// C4100 unreferenced formal parameter, C4127 conditional expression is constant,
// C4482 enum used in qualified name. Keep /W4 for our own code, silence them for the SDK.
#pragma warning(push)
#pragma warning(disable: 4100 4127 4482)
#include <Debug.h>          // DebugLog / ErrorLog (KenshiLib)
#include <kenshi/Kenshi.h>  // KenshiLib::GetKenshiVersion()
#pragma warning(pop)

#include "version.h"
#include "klog.h"
#include "tick.h"
#include "ironman_gate.h"
#include "death_sensor.h"

#if KENSHI_IRONMAN_TRACER
#include "tracer.h"
#endif

// RE_Kenshi plugin entry point.
// Keep the exact declaration used by the official examples (C++ linkage, no extern "C"):
// the loader resolves the MSVC-mangled name, and this DLL must be built with the
// VS2010 x64 toolset so that mangling and ABI match.
// Game globals (ou, key, gui, ...) may still be null at this point: install hooks only,
// never dereference game state inside startPlugin().
__declspec(dllexport) void startPlugin()
{
    // Not const: the inline accessors of BinaryVersion are declared non-const in Kenshi.h.
    KenshiLib::BinaryVersion kenshiVersion = KenshiLib::GetKenshiVersion();

    DebugLog(std::string("KenshiIronMan ") + KENSHI_IRONMAN_VERSION_STRING
        + " loaded. Kenshi version: " + kenshiVersion.ToString());

    if (kenshiVersion.GetPlatform() == KenshiLib::BinaryVersion::UNKNOWN)
    {
        // No Ironman enforcement on an unsupported binary: every game RVA comes from
        // KenshiLib's per-version table, which is missing for this executable.
        ErrorLog("KenshiIronMan: unknown Kenshi binary, Ironman rules are NOT enforced.");
    }
    else
    {
        // Ironman gate (Step 3, D16): the session state machine and the 11
        // permanent save/load hooks. Only on a supported binary: the gate
        // blocks and rewrites game state, a wrong RVA table is not an option.
        if (ironman_gate::install())
            DebugLog("KenshiIronMan ironman gate: all 18 hooks installed.");
        else
            ErrorLog("KenshiIronMan ironman gate: some hooks FAILED to install (see log above).");
    }

    // Permanent log clock (D15): must run before any hook can log.
    klog::initTiming();

    // Permanent tick hub (D14): the single detour on
    // GameWorld::_NV_mainLoop_GPUSensitiveStuff; dispatches to the tracer
    // pulse (tracer builds only) and the death sensor.
    if (tick::install())
        DebugLog("KenshiIronMan tick hub: hook installed.");
    else
        ErrorLog("KenshiIronMan tick hub: hook FAILED to install.");

#if KENSHI_IRONMAN_TRACER
    // Step 1 tracer (log-only, no behaviour change). Game globals may be null
    // here: install() only resolves addresses and adds the hooks.
    if (tracer::install())
        DebugLog("KenshiIronMan tracer: all hooks installed.");
    else
        ErrorLog("KenshiIronMan tracer: some hooks FAILED to install (see log above).");
#endif
}

#pragma once

// Step 1 tracer: log-only hooks, no behaviour change (PLAN.md D10).
// install() returns false when at least one hook failed to be added.

#if KENSHI_IRONMAN_TRACER

namespace tracer
{
    // Installs all logging hooks through KenshiLib::AddHook. Call exactly once
    // from startPlugin() after the version check; game globals may still be null.
    bool install();
}

#endif // KENSHI_IRONMAN_TRACER

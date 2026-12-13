// Shared one-hook installer (Step 8.1b dedup): implementation.

#include "hook_install.h"

#pragma warning(push)
#pragma warning(disable: 4100 4127 4482 4481 4512 4091 4005)
#include <Debug.h>          // DebugLog / ErrorLog (free functions)
#include <core/Functions.h> // KenshiLib::AddHook
#include <string>
#pragma warning(pop)

namespace hook_install
{
    int add(const char* owner, const char* name, void* target,
            void* detour, void** original)
    {
        if (KenshiLib::AddHook(target, detour, original) == KenshiLib::SUCCESS)
            return 0;
        // ErrorLog is a free function declared in Debug.h (no KenshiLib namespace).
        ErrorLog(std::string("KenshiIronMan ").append(owner)
                     .append(": hook FAILED: ").append(name).c_str());
        return 1;
    }
}

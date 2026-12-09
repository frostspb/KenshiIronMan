#include <Windows.h>

// No plugin logic here: DllMain runs under the loader lock. RE_Kenshi calls
// startPlugin() (plugin.cpp) explicitly once the mod is enabled.
BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID /*reserved*/)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(module);
    }
    return TRUE;
}

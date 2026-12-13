#pragma once

// Shared game-memory string reading (Step 8.1b dedup): one implementation
// instead of the former identical copies in tracer_state.cpp and
// death_sensor.cpp. Reads a std::string that lives in game memory into a
// fixed buffer; only POD fields of the VS2010 std::string layout (0x28
// bytes) are touched, so it is safe to call from an SEH __try collector
// (no object requiring unwinding is created).

#include <string.h>
#include <string>

namespace game_text
{
    inline bool readGameString(const std::string* s, char* dst, size_t cap)
    {
        if (dst == 0 || cap == 0)
            return false;
        dst[0] = '\0';
        if (s == 0)
            return false;
        const char* p = s->c_str();
        if (p == 0)
            return false;
        strncpy_s(dst, cap, p, _TRUNCATE);
        return true;
    }
}

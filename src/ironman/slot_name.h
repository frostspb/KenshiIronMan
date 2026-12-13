#pragma once

// Pure ASCII slot-name sanitizing (Step 8.1b extraction from
// ironman_gate.cpp ensureRunSlotNamed): engine-free, Win32-only
// (MultiByteToWideChar) - unit-testable (tests/test_main.cpp).

#include <string>

namespace slot_name
{
    // Transliterates a UTF-8 squad-leader display name into a pure-ASCII
    // save-slot fragment (Step 6.2b): Cyrillic -> Latin (Vasya-style
    // scheme, Yo/yo for U+0401/0451, hard/soft signs dropped), other
    // characters pass an [A-Za-z0-9_-] filter, spaces become '_',
    // everything else (other scripts, punctuation) is dropped, output is
    // capped at 24 chars. Returns "" when nothing usable is left (the
    // caller then keeps its timestamp placeholder) - also for invalid
    // UTF-8 (strict conversion, never a half-decode).
    std::string sanitizeLeaderName(const std::string& utf8Name);
}

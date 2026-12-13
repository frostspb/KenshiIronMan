#pragma once

// ironman_passport internal helpers exposed for the unit tests
// (tests/test_main.cpp, Step 8.2). NOT part of the game-facing API
// (ironman_passport.h): these are the pure string/checksum/name helpers
// the tests pin down. Game code uses only ironman_passport.h plus the
// withTrailingSlash path helper (ironman_gate.cpp joinDir).

#include <string>
#include <vector>

#include "ironman_passport.h"

namespace ironman_passport
{
    // Byte-preserving widen/narrow (lock/registry content is plain ASCII).
    std::wstring widen(const std::string& s);
    std::string narrow(const std::wstring& w);

    // Ensures the string ends with exactly one backslash (or is empty).
    std::string withTrailingSlash(const std::string& dir);

    // "key=value" line parser (one line per value, no escaping needed).
    std::string findValue(const std::string& content, const char* key);

    // Status field -> RunStatus (anything but "DEAD"/"ALIVE" counts as
    // not found: the writer only ever emits those two).
    RunStatus parseStatus(const std::string& field);

    // Trims trailing \r / \n / space.
    std::string trimEol(std::string s);

    // FNV-1a 64 (offset basis 14695981039346656037, prime 1099511628211).
    unsigned __int64 fnv1a64(const std::string& s);

    // Checksum of the five '|'-separated fields, salted; empty when no
    // salt exists (broken environment) - the writer then emits a legacy
    // 5-field line.
    std::string registryChecksum(const std::string& salt, const std::string& line5);

    // Splits a registry line into its '|'-fields (no empty trailing field).
    void splitFields(const std::string& line, std::vector<std::string>& fields);

    // Step 7 quarantine naming (pure, no file system access):
    // variant 1 -> <parent>\_dead_<name>, variant N -> ...-N.
    std::string quarantineTargetName(const std::string& parent,
                                     const std::string& name, unsigned variant);

    // First free quarantine target: asks exists(target, ctx) for
    // _dead_<name>, _dead_<name>-2, -3, ... Returns "" when 999 variants
    // are all taken; lastTried (optional) then holds the 999th candidate.
    std::string firstFreeQuarantineTarget(const std::string& parent,
                                          const std::string& name,
                                          bool (*exists)(const std::string& target, void* ctx),
                                          void* ctx, std::string* lastTried);
}

#pragma once

// Ironman passport (PLAN.md Step 3.0, D16): pure Win32 file I/O, NO Kenshi
// SDK dependency. Owns the run identity and its two on-disk artifacts:
//
//   <save folder>\ironman.lock     key=value: version / run_id / slot / created_utc
//   %LOCALAPPDATA%\RE_Kenshi\ironman_registry.dat
//                                  one line per run: run_id|status|slot|created_utc|updated_utc
//
// All writes are atomic (tmp file -> FlushFileBuffers -> MoveFileExW with
// REPLACE_EXISTING | WRITE_THROUGH), so a crash mid-write can never leave a
// truncated passport or registry behind (rule N1: crash-safe saves).

#include <string>

namespace ironman_passport
{
    // Parsed ironman.lock. valid = false when the file is missing/corrupt.
    struct LockData
    {
        bool valid;
        int version;
        std::string runId;      // GUID string
        std::string slot;       // save folder name the lock lives in
        std::string createdUtc; // ISO-8601 UTC
        LockData() : valid(false), version(0) {}
    };

    // Fresh run identity: a new GUID via CoCreateGuid (braces stripped).
    std::string newRunId();

    // Auto-generated slot name for a new run: Ironman-YYYYMMDD-HHMMSS (Q1).
    std::string makeSlotName();

    // Current UTC time, ISO-8601: 2026-12-11T18:30:00Z.
    std::string utcNowIso();

    // Full path of the registry file (%LOCALAPPDATA%\RE_Kenshi\ironman_registry.dat).
    std::string registryPath();

    // Reads <saveDir>\ironman.lock. saveDir is the slot folder (no trailing slash).
    LockData readLock(const std::string& saveDir);

    // Atomically (re)writes <saveDir>\ironman.lock. Idempotent: called after
    // EVERY completed autosave (SaveFileSystem may recreate the slot folder).
    bool writeLock(const std::string& saveDir, const std::string& runId,
                   const std::string& slot, const std::string& createdUtc);

    // Upserts the run's line in ironman_registry.dat (status "ALIVE"; "DEAD"
    // is only set by Step 7). Creates %LOCALAPPDATA%\RE_Kenshi on demand.
    bool registerRun(const std::string& runId, const std::string& slot,
                     const std::string& createdUtc, const char* status);
}

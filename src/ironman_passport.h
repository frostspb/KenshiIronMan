#pragma once

// Ironman passport (PLAN.md Step 3.0, D16): pure Win32 file I/O, NO Kenshi
// SDK dependency. Owns the run identity and its two on-disk artifacts:
//
//   <save folder>\ironman.lock     key=value: version / run_id / slot / created_utc
//   %LOCALAPPDATA%\RE_Kenshi\ironman_registry.dat
//                                  one line per run: run_id|status|slot|created_utc|updated_utc|checksum
//                                  (Step 6.3: checksum = salted FNV-1a-64 of the
//                                  five fields, salt kept in ironman.salt next
//                                  to the registry; a bad-checksum line is
//                                  ignored by the lookups)
//   %LOCALAPPDATA%\RE_Kenshi\ironman.salt
//                                  64 hex chars, created once on first use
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

    // Step 4 load gate (R5): registry line lookups. The registry file is
    // small, so it is re-read from disk on every query.
    enum RunStatus
    {
        RUN_NOT_FOUND = 0, // no line matches (also: no/unknown status field)
        RUN_ALIVE,         // status field == "ALIVE"
        RUN_DEAD           // status field == "DEAD" (set by Step 7)
    };

    // Line lookup by run_id (field 0) - the normal path via ironman.lock.
    RunStatus runStatusByRunId(const std::string& runId);

    // Line lookup by slot folder name (field 2) - the tamper check for a
    // slot whose ironman.lock was deleted by hand while its registry line
    // still exists (Step 6.3 adds checksums on top of this). Checksum-failed
    // lines are ignored here (they read RUN_NOT_FOUND).
    RunStatus runStatusBySlot(const std::string& slot);

    // Step 6.3 fix (2026-12-12): checksum-IGNORING existence check - true
    // when ANY registry line carries this slot, including lines whose
    // checksum failed (salt regenerated, hand edit, pre-6.3 5-field line).
    // Used by the gate's no-lock branch so a deleted ironman.lock cannot
    // launder a slot the registry still remembers into a legacy save.
    bool slotRegistered(const std::string& slot);
}

// Ironman passport (PLAN.md Step 3.0, D16): implementation.
//
// Pure Win32 (no Kenshi SDK include): the module must stay testable and
// linkable in any build. Every write goes through writeFileAtomic():
//   <path>.tmp -> WriteFile -> FlushFileBuffers -> CloseHandle ->
//   MoveFileExW(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)
// A reader can therefore only ever observe the old or the new complete file.

#include "ironman_passport.h"
#include "ironman_passport_internal.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <objbase.h> // CoCreateGuid, StringFromGUIDW
#include <stdio.h>
#include <string.h>
#include <vector>

namespace ironman_passport {

// Step 8.1b: the helpers below (widen..splitFields, declared in
// ironman_passport_internal.h) are at namespace scope so the unit tests
// can link them; everything after splitFields stays TU-local.

// Paths and lock content are plain ASCII (GUID hex, digits, '-'; slot names
// are transliterated to ASCII by ensureRunSlotNamed since Step 6.2b), so a
// naive widen is sufficient and avoids any code-page dependency.
std::wstring widen(const std::string& s)
{
    std::wstring w;
    w.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i)
        w.push_back((unsigned char)s[i]);
    return w;
}

std::string narrow(const std::wstring& w)
{
    std::string s;
    s.reserve(w.size());
    for (size_t i = 0; i < w.size(); ++i)
        s.push_back((char)w[i]);
    return s;
}

// Ensures the string ends with exactly one backslash (or is empty).
std::string withTrailingSlash(const std::string& dir)
{
    if (dir.empty())
        return dir;
    if (dir[dir.size() - 1] == '\\' || dir[dir.size() - 1] == '/')
        return dir;
    return dir + "\\";
}

// Atomic file write; see the file header comment for the protocol.
bool writeFileAtomic(const std::wstring& path, const std::string& content)
{
    std::wstring tmp = path + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return false;

    BOOL ok = TRUE;
    if (!content.empty())
    {
        DWORD written = 0;
        ok = WriteFile(h, content.data(), (DWORD)content.size(), &written, NULL)
             && written == (DWORD)content.size();
    }
    ok = ok && FlushFileBuffers(h);
    CloseHandle(h);

    if (!ok)
    {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

bool readFileToString(const std::wstring& path, std::string& out)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    out.clear();
    char buf[4096];
    DWORD got = 0;
    for (;;)
    {
        if (!ReadFile(h, buf, sizeof(buf), &got, NULL) || got == 0)
            break;
        out.append(buf, got);
    }
    CloseHandle(h);
    return true;
}

// "key=value" line parser (one line per value, no escaping needed).
std::string findValue(const std::string& content, const char* key)
{
    const size_t keyLen = strlen(key);
    size_t pos = 0;
    while (pos < content.size())
    {
        const size_t eol = content.find('\n', pos);
        const size_t lineEnd = (eol == std::string::npos) ? content.size() : eol;
        std::string line = content.substr(pos, lineEnd - pos);
        while (!line.empty() && (line[line.size() - 1] == '\r'))
            line.erase(line.size() - 1);
        if (line.size() > keyLen + 1 && line.compare(0, keyLen, key) == 0
            && line[keyLen] == '=')
            return line.substr(keyLen + 1);
        pos = (eol == std::string::npos) ? content.size() : eol + 1;
    }
    return std::string();
}

// Status field -> RunStatus (anything but "DEAD"/"ALIVE" counts as not
// found: the writer only ever emits those two).
ironman_passport::RunStatus parseStatus(const std::string& field)
{
    if (field == "DEAD")
        return ironman_passport::RUN_DEAD;
    if (field == "ALIVE")
        return ironman_passport::RUN_ALIVE;
    return ironman_passport::RUN_NOT_FOUND;
}

// --- Step 6.3: salted FNV-1a-64 registry checksum -----------------------
// A registry line gains a 6th field: hex(FNV-1a-64(salt + "|" + the five
// '|' fields)). The salt (64 hex chars) lives in ironman.salt next to the
// registry and is created on first use. A line with a missing/mismatching
// checksum (hand-edited status, replaced registry, pre-6.3 5-field line) is
// IGNORED by the lookups -> its run reads NOT_FOUND -> a slot holding a
// valid ironman.lock then loads as BLOCK_TAMPERED (registry-deletion desync
// check, PLAN.md 6.3). Threat model: casual text-editor editing, not a
// reversing attacker (owner's choice: salted FNV over HMAC, 2026-12-12).

std::string trimEol(std::string s)
{
    while (!s.empty() && (s[s.size() - 1] == '\r' || s[s.size() - 1] == '\n'
        || s[s.size() - 1] == ' '))
        s.erase(s.size() - 1);
    return s;
}

std::string saltFilePath()
{
    wchar_t appData[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", appData, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return std::string();
    return narrow(appData) + "\\RE_Kenshi\\ironman.salt";
}

// Reads (or creates once) the salt file. Two GUIDs = 64 hex chars.
std::string getOrCreateSalt()
{
    const std::string path = saltFilePath();
    if (path.empty())
        return std::string();
    std::string salt;
    if (readFileToString(widen(path), salt))
    {
        salt = trimEol(salt);
        if (!salt.empty())
            return salt;
    }
    const std::string fresh = newRunId() + newRunId();
    const size_t slash = path.rfind('\\');
    if (slash != std::string::npos)
        CreateDirectoryW(widen(path.substr(0, slash)).c_str(), NULL);
    writeFileAtomic(widen(path), fresh + "\n");
    return fresh;
}

unsigned __int64 fnv1a64(const std::string& s)
{
    unsigned __int64 h = 14695981039346656037ULL; // FNV-1a 64 offset basis
    for (size_t i = 0; i < s.size(); ++i)
    {
        h ^= (unsigned char)s[i];
        h *= 1099511628211ULL; // FNV-1a 64 prime
    }
    return h;
}

// Checksum of the five '|'-separated fields, salted; empty when no salt
// exists (broken environment) - the writer then emits a legacy 5-field line.
std::string registryChecksum(const std::string& salt, const std::string& line5)
{
    if (salt.empty())
        return std::string();
    char buf[32];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%016I64X",
        fnv1a64(salt + "|" + line5));
    return std::string(buf);
}

// Splits a registry line into its '|'-fields (no empty trailing field).
void splitFields(const std::string& line, std::vector<std::string>& fields)
{
    fields.clear();
    fields.reserve(6);
    size_t f = 0;
    while (f <= line.size())
    {
        const size_t bar = line.find('|', f);
        const size_t fEnd = (bar == std::string::npos) ? line.size() : bar;
        fields.push_back(line.substr(f, fEnd - f));
        if (bar == std::string::npos)
            break;
        f = bar + 1;
    }
}

// Step 8.1b: the pure helpers above (declared in ironman_passport_internal.h)
// left the anonymous namespace so the unit tests can link them; everything
// below (runStatusLookup and later helpers) stays TU-local.

namespace {

// Shared registry scan: returns the status of the FIRST line whose
// matchIndex-th '|'-field equals value. matchIndex 0 = run_id, 2 = slot.
ironman_passport::RunStatus runStatusLookup(int matchIndex, const std::string& value)
{
    if (value.empty())
        return ironman_passport::RUN_NOT_FOUND;
    const std::string regPath = registryPath();
    if (regPath.empty())
        return ironman_passport::RUN_NOT_FOUND;
    std::string content;
    if (!readFileToString(widen(regPath), content))
        return ironman_passport::RUN_NOT_FOUND; // no registry file yet

    size_t pos = 0;
    while (pos < content.size())
    {
        const size_t eol = content.find('\n', pos);
        const size_t lineEnd = (eol == std::string::npos) ? content.size() : eol;
        std::string line = content.substr(pos, lineEnd - pos);
        while (!line.empty() && line[line.size() - 1] == '\r')
            line.erase(line.size() - 1);
        pos = (eol == std::string::npos) ? content.size() : eol + 1;
        if (line.empty())
            continue;

        // line = run_id|status|slot|created_utc|updated_utc[|checksum]
        std::vector<std::string> fields;
        splitFields(line, fields);
        if (fields.size() >= 2 && matchIndex < (int)fields.size()
            && fields[matchIndex] == value)
        {
            // Step 6.3 checksum gate: a line without a valid checksum is
            // ignored (hand-edited / replaced / pre-6.3 5-field line). Only
            // a salt-less environment (no LOCALAPPDATA) accepts 5-field lines.
            const std::string salt = getOrCreateSalt();
            bool lineOk = false;
            if (fields.size() >= 6 && !fields[5].empty())
            {
                const std::string line5 = fields[0] + "|" + fields[1] + "|"
                    + fields[2] + "|" + fields[3] + "|" + fields[4];
                lineOk = !salt.empty()
                    && fields[5] == registryChecksum(salt, line5);
            }
            else
            {
                lineOk = salt.empty();
            }
            if (lineOk)
                return parseStatus(fields[1]);
            // fall through: the tampered line does not exist for us
        }
    }
    return ironman_passport::RUN_NOT_FOUND;
}

} // namespace

// --- Step 8.1b: quarantine naming, extracted pure -------------------------
// 0.8.1: _dead_<name>, or _dead_<name>-2, -3, ... when an earlier dead
// run already owns that name (a repeated leader name used to make the
// quarantine skip forever). 999 corpses of one slot name = give up.
const unsigned c_maxQuarantineVariants = 999;

std::string quarantineTargetName(const std::string& parent,
                                 const std::string& name, unsigned variant)
{
    std::string target = parent + "\\_dead_" + name;
    if (variant > 1)
    {
        char suffix[16];
        _snprintf_s(suffix, sizeof(suffix), _TRUNCATE, "-%u", variant);
        target += suffix;
    }
    return target;
}

std::string firstFreeQuarantineTarget(const std::string& parent,
                                      const std::string& name,
                                      bool (*exists)(const std::string& target, void* ctx),
                                      void* ctx, std::string* lastTried)
{
    for (unsigned variant = 1;; ++variant)
    {
        const std::string target = quarantineTargetName(parent, name, variant);
        if (lastTried != 0)
            *lastTried = target;
        if (!exists(target, ctx))
            return target;
        if (variant >= c_maxQuarantineVariants)
            return std::string();
    }
}

std::string newRunId()
{
    GUID g;
    if (CoCreateGuid(&g) != S_OK)
        return std::string();
    // Format manually: StringFromGUIDW is not visible through the VC10
    // WIN32_LEAN_AND_MEAN header chain, and we need no braces anyway.
    char buf[64];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE,
        "%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X",
        g.Data1, g.Data2, g.Data3,
        g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3],
        g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
    return std::string(buf);
}

std::string makeSlotName()
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    char buf[64];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "Ironman-%04u%02u%02u-%02u%02u%02u",
        t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return std::string(buf);
}

std::string utcNowIso()
{
    SYSTEMTIME t;
    GetSystemTime(&t);
    char buf[64];
    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%04u-%02u-%02uT%02u:%02u:%02uZ",
        t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return std::string(buf);
}

std::string registryPath()
{
    wchar_t appData[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", appData, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return std::string();
    return narrow(appData) + "\\RE_Kenshi\\ironman_registry.dat";
}

ironman_passport::LockData readLock(const std::string& saveDir)
{
    LockData d;
    std::string content;
    if (saveDir.empty())
        return d;
    if (!readFileToString(widen(withTrailingSlash(saveDir) + "ironman.lock"), content))
        return d;
    d.runId = findValue(content, "run_id");
    d.slot = findValue(content, "slot");
    d.createdUtc = findValue(content, "created_utc");
    const std::string ver = findValue(content, "version");
    d.version = ver.empty() ? 0 : atoi(ver.c_str());
    // Require the identity fields: a lock without run_id is not a passport.
    d.valid = (!d.runId.empty() && !d.slot.empty() && d.version > 0);
    return d;
}

bool writeLock(const std::string& saveDir, const std::string& runId,
               const std::string& slot, const std::string& createdUtc)
{
    if (saveDir.empty() || runId.empty() || slot.empty())
        return false;
    std::string content;
    content += "version=1\n";
    content += "run_id=" + runId + "\n";
    content += "slot=" + slot + "\n";
    content += "created_utc=" + createdUtc + "\n";
    return writeFileAtomic(widen(withTrailingSlash(saveDir) + "ironman.lock"), content);
}

bool registerRun(const std::string& runId, const std::string& slot,
                 const std::string& createdUtc, const char* status)
{
    if (runId.empty())
        return false;

    const std::string regPath = registryPath();
    if (regPath.empty())
        return false;

    // Create %LOCALAPPDATA%\RE_Kenshi on demand (ignore "already exists").
    const size_t slash = regPath.rfind('\\');
    if (slash != std::string::npos)
    {
        const std::wstring dir = widen(regPath.substr(0, slash));
        CreateDirectoryW(dir.c_str(), NULL);
    }

    // Upsert: replace the line with a matching run_id, keep everything else.
    std::string content;
    readFileToString(widen(regPath), content);

    const std::string line5 = runId + "|" + status + "|" + slot + "|"
        + createdUtc + "|" + utcNowIso();
    // Step 6.3: append the salted FNV-1a-64 checksum as the 6th field (the
    // salt is created on first use; without it we degrade to a 5-field line).
    const std::string checksum = registryChecksum(getOrCreateSalt(), line5);
    const std::string newLine = checksum.empty() ? line5 : line5 + "|" + checksum;
    std::string merged;
    bool replaced = false;
    size_t pos = 0;
    while (pos <= content.size() && !content.empty())
    {
        const size_t eol = content.find('\n', pos);
        const size_t lineEnd = (eol == std::string::npos) ? content.size() : eol;
        std::string line = content.substr(pos, lineEnd - pos);
        while (!line.empty() && line[line.size() - 1] == '\r')
            line.erase(line.size() - 1);
        pos = (eol == std::string::npos) ? content.size() + 1 : eol + 1;
        if (line.empty())
            continue;
        if (line.compare(0, runId.size() + 1, runId + "|") == 0)
        {
            merged += newLine + "\n"; // update timestamps of the matching run
            replaced = true;
        }
        else
        {
            merged += line + "\n";
        }
    }
    if (!replaced)
        merged += newLine + "\n";

    return writeFileAtomic(widen(regPath), merged);
}

ironman_passport::RunStatus runStatusByRunId(const std::string& runId)
{
    return runStatusLookup(0, runId);
}

ironman_passport::RunStatus runStatusBySlot(const std::string& slot)
{
    return runStatusLookup(2, slot);
}

// exists() predicate for firstFreeQuarantineTarget: real disk check
// (anything with attributes counts as taken, file or folder).
bool pathExistsOnDisk(const std::string& path, void*)
{
    return GetFileAttributesW(widen(path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

int quarantineSlotFolder(const std::string& saveDir, const std::string& runId,
                         bool dryRun, std::string* targetOut,
                         unsigned long* lastError)
{
    if (targetOut != 0)
        targetOut->clear();
    if (lastError != 0)
        *lastError = 0;

    if (saveDir.empty() || runId.empty())
        return 3;

    // Folder must exist (a run that died before its first save has none).
    const DWORD attrs = GetFileAttributesW(widen(saveDir).c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0)
        return 2;

    // R7: only a folder holding a VALID lock of THIS run may be touched.
    const LockData lock = readLock(saveDir);
    if (!lock.valid || lock.runId != runId)
        return 3;

    // <parent>\<name> -> <parent>\_dead_<name>
    const size_t slash = saveDir.rfind('\\');
    if (slash == std::string::npos || slash + 1 >= saveDir.size())
        return 3; // unexpected path shape; refuse rather than guess
    const std::string parent = saveDir.substr(0, slash);
    const std::string name = saveDir.substr(slash + 1);

    // 0.8.1 (Step 8.1b: naming extracted to firstFreeQuarantineTarget):
    // _dead_<name>, or _dead_<name>-2, -3, ... when an earlier dead run
    // already owns that name; 999 corpses of one slot name = give up (4).
    std::string lastTried;
    const std::string target = firstFreeQuarantineTarget(parent, name,
                                                         pathExistsOnDisk, 0, &lastTried);
    // targetOut mirrors the pre-8.1b behavior: the chosen target, or the
    // 999th (given-up) candidate on code 4.
    if (targetOut != 0)
        *targetOut = target.empty() ? lastTried : target;
    if (target.empty())
        return 4;

    if (dryRun)
        return 1;

    // Same-volume rename = one atomic NTFS metadata operation (WRITE_THROUGH
    // only matters for a copy+delete fallback, which never happens here).
    if (!MoveFileExW(widen(saveDir).c_str(), widen(target).c_str(),
                     MOVEFILE_WRITE_THROUGH))
    {
        if (lastError != 0)
            *lastError = (unsigned long)GetLastError();
        return -1;
    }
    return 0;
}

bool slotRegistered(const std::string& slot)
{
    // Checksum-IGNORING scan (contrast with runStatusLookup): any non-empty
    // line whose slot field (index 2) matches counts, valid checksum or not.
    // Rationale (owner test 2026-12-12, step6_mygui_ok): after ironman.lock
    // was deleted, the slot's registry line had a dead checksum (the salt
    // file was regenerated after the line was written) - runStatusBySlot
    // read NOT_FOUND and the load passed as ALLOW_LEGACY. A slot the
    // registry remembers must never load without its lock.
    if (slot.empty())
        return false;
    const std::string regPath = registryPath();
    if (regPath.empty())
        return false;
    std::string content;
    if (!readFileToString(widen(regPath), content))
        return false; // no registry file yet

    size_t pos = 0;
    while (pos < content.size())
    {
        const size_t eol = content.find('\n', pos);
        const size_t lineEnd = (eol == std::string::npos) ? content.size() : eol;
        std::string line = content.substr(pos, lineEnd - pos);
        while (!line.empty() && (line[line.size() - 1] == '\r'))
            line.erase(line.size() - 1);
        pos = (eol == std::string::npos) ? content.size() : eol + 1;
        if (line.empty())
            continue;
        std::vector<std::string> fields;
        splitFields(line, fields);
        if (fields.size() > 2 && fields[2] == slot)
            return true;
    }
    return false;
}

} // namespace ironman_passport

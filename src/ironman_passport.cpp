// Ironman passport (PLAN.md Step 3.0, D16): implementation.
//
// Pure Win32 (no Kenshi SDK include): the module must stay testable and
// linkable in any build. Every write goes through writeFileAtomic():
//   <path>.tmp -> WriteFile -> FlushFileBuffers -> CloseHandle ->
//   MoveFileExW(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)
// A reader can therefore only ever observe the old or the new complete file.

#include "ironman_passport.h"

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

namespace {

// Paths and lock content are plain ASCII (GUID hex, digits, '-'); a naive
// widen is sufficient and avoids any code-page dependency.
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

        // line = run_id|status|slot|created_utc|updated_utc
        std::vector<std::string> fields;
        fields.reserve(5);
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
        if (fields.size() >= 2 && matchIndex < (int)fields.size()
            && fields[matchIndex] == value)
            return parseStatus(fields[1]);
    }
    return ironman_passport::RUN_NOT_FOUND;
}

} // namespace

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

    const std::string newLine = runId + "|" + status + "|" + slot + "|"
        + createdUtc + "|" + utcNowIso();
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

} // namespace ironman_passport

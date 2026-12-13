// KenshiIronMan unit tests (PLAN.md Step 8.2): pure-logic coverage of the
// engine-free modules. Hand-rolled CHECK harness: VC10 (C++0x subset) cannot
// host gtest/catch, and the point is pinning behaviour, not framework
// features. Exit code 0 = all checks passed (CTest contract).
//
// Covered:
//   slot_name::sanitizeLeaderName  - Cyrillic transliteration, ASCII filter,
//                                    24-char cap, strict UTF-8, fallbacks.
//   ironman_passport::fnv1a64      - reference FNV-1a 64 vectors.
//   registryChecksum               - salted hex format, empty-salt rule.
//   splitFields / findValue / parseStatus / trimEol - registry/lock parsing.
//   widen / narrow / withTrailingSlash - path + string helpers.
//   quarantineTargetName / firstFreeQuarantineTarget - _dead_<slot> naming.
//   newgame_mode - the v1.1.0 Ironman/vanilla checkbox request state
//                  (default ON, one-shot BEGIN capture, reset semantics).

#include <stdio.h>
#include <string>
#include <vector>

#include "slot_name.h"
#include "ironman_passport_internal.h"
#include "newgame_mode.h"

// ------------------------------------------------------------------ harness

static int s_checks = 0;
static int s_failures = 0;

static void checkStr(const char* what, const std::string& actual,
                     const std::string& expected, int line)
{
    ++s_checks;
    if (actual != expected)
    {
        ++s_failures;
        printf("FAIL (line %d) %s: expected \"%s\", got \"%s\"\n",
               line, what, expected.c_str(), actual.c_str());
    }
}

static void checkU64(const char* what, unsigned __int64 actual,
                     unsigned __int64 expected, int line)
{
    ++s_checks;
    if (actual != expected)
    {
        ++s_failures;
        printf("FAIL (line %d) %s: expected %016I64X, got %016I64X\n",
               line, what, expected, actual);
    }
}

static void checkInt(const char* what, int actual, int expected, int line)
{
    ++s_checks;
    if (actual != expected)
    {
        ++s_failures;
        printf("FAIL (line %d) %s: expected %d, got %d\n",
               line, what, expected, actual);
    }
}

#define CHECK_STR(actual, expected) checkStr(#actual, (actual), (expected), __LINE__)
#define CHECK_U64(actual, expected) checkU64(#actual, (actual), (expected), __LINE__)
#define CHECK_INT(actual, expected) checkInt(#actual, (actual), (expected), __LINE__)

// ------------------------------------------------------------------ slot_name

static void testSanitizeLeaderName()
{
    // "Vasya" in UTF-8 (D0 92 D0 B0 D1 81 D1 8F).
    CHECK_STR(slot_name::sanitizeLeaderName("\xD0\x92\xD0\xB0\xD1\x81\xD1\x8F"), "Vasya");
    // "Vasya Pupkin" - space becomes '_'.
    CHECK_STR(slot_name::sanitizeLeaderName(
        "\xD0\x92\xD0\xB0\xD1\x81\xD1\x8F \xD0\x9F\xD1\x83\xD0\xBF\xD0\xBA\xD0\xB8\xD0\xBD"),
        "Vasya_Pupkin");
    // "YOyo" (U+0401 / U+0451) handled inline, not by the table.
    CHECK_STR(slot_name::sanitizeLeaderName("\xD0\x81\xD1\x91"), "Yoyo");
    // "ZHSHCH" (U+0416 / U+0429): multi-letter table entries.
    CHECK_STR(slot_name::sanitizeLeaderName("\xD0\x96\xD0\xA9"), "ZhSch");
    // Hard/soft signs are dropped: "h" + U+041A (K) + U+044C (soft, dropped) + "t".
    CHECK_STR(slot_name::sanitizeLeaderName("h\xD0\x9A\xD1\x8C" "t"), "hKt");
    // Pure ASCII passes the [A-Za-z0-9_-] filter untouched.
    CHECK_STR(slot_name::sanitizeLeaderName("Bob-7_x"), "Bob-7_x");
    // Punctuation / symbols are dropped; nothing left -> "" (placeholder rule).
    CHECK_STR(slot_name::sanitizeLeaderName("!!!///"), "");
    CHECK_STR(slot_name::sanitizeLeaderName(""), "");
    // Invalid UTF-8 fails the whole conversion -> "" (never a half-decode).
    CHECK_STR(slot_name::sanitizeLeaderName("\xFF\xFE"), "");
    CHECK_STR(slot_name::sanitizeLeaderName("\xC3"), "");
    // 24-char cap, cut inside a multi-letter transliteration.
    CHECK_STR(slot_name::sanitizeLeaderName("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"), "AAAAAAAAAAAAAAAAAAAAAAAA");
    CHECK_INT((int)slot_name::sanitizeLeaderName(
        "\xD0\x96\xD0\x96\xD0\x96\xD0\x96\xD0\x96\xD0\x96\xD0\x96\xD0\x96\xD0\x96\xD0\x96\xD0\x96\xD0\x96"
        "\xD0\x96\xD0\x96\xD0\x96\xD0\x96").size(), 24); // "Zh" x13 = 26 -> 24
}

// ------------------------------------------------------- passport pure logic

static void testFnv1a64()
{
    // Reference FNV-1a 64 vectors (from the FNV test suite).
    CHECK_U64(ironman_passport::fnv1a64(""), 0xcbf29ce484222325ULL);
    CHECK_U64(ironman_passport::fnv1a64("a"), 0xaf63dc4c8601ec8cULL);
    CHECK_U64(ironman_passport::fnv1a64("foobar"), 0x85944171f73967e8ULL);
}

static void testRegistryChecksum()
{
    // Empty salt (broken environment) -> legacy 5-field line, no checksum.
    CHECK_STR(ironman_passport::registryChecksum("", "a|b"), "");
    // Format: uppercase 16-hex of FNV-1a-64(salt + "|" + line5).
    char expected[32];
    const unsigned __int64 h = ironman_passport::fnv1a64("SALT|a|b");
    sprintf_s(expected, sizeof(expected), "%016I64X", h);
    CHECK_STR(ironman_passport::registryChecksum("SALT", "a|b"), expected);
}

static void testParsing()
{
    using namespace ironman_passport;

    // findValue: \r\n and \n endings, key-prefix must not match.
    const std::string lock = "version=1\r\nrun_id=ABC\nslot=Ironman-X\n";
    CHECK_STR(findValue(lock, "run_id"), "ABC");
    CHECK_STR(findValue(lock, "slot"), "Ironman-X");
    CHECK_STR(findValue(lock, "missing"), "");
    CHECK_STR(findValue("version=1\nverbose=1\n", "version"), "1"); // no prefix bleed
    CHECK_STR(findValue("run_idx=1\n", "run_id"), "");

    // parseStatus: writer only emits ALIVE/DEAD; anything else = not found.
    CHECK_INT(parseStatus("DEAD"), RUN_DEAD);
    CHECK_INT(parseStatus("ALIVE"), RUN_ALIVE);
    CHECK_INT(parseStatus("dead"), RUN_NOT_FOUND);
    CHECK_INT(parseStatus(""), RUN_NOT_FOUND);
    CHECK_INT(parseStatus("TAMPERED"), RUN_NOT_FOUND);

    // trimEol: trailing \r / \n / space.
    CHECK_STR(trimEol("x\r\n"), "x");
    CHECK_STR(trimEol("x \n\r "), "x");
    CHECK_STR(trimEol("x"), "x");
    CHECK_STR(trimEol(""), "");

    // splitFields: 5-field legacy line, 6-field line, empty middle field.
    std::vector<std::string> fields;
    splitFields("r|s|slot|c|u", fields);
    CHECK_INT((int)fields.size(), 5);
    CHECK_STR(fields[2], "slot");
    splitFields("r|s|slot|c|u|CHK", fields);
    CHECK_INT((int)fields.size(), 6);
    CHECK_STR(fields[5], "CHK");
    splitFields("r||slot", fields);
    CHECK_INT((int)fields.size(), 3);
    CHECK_STR(fields[1], "");
    splitFields("single", fields);
    CHECK_INT((int)fields.size(), 1);
    CHECK_STR(fields[0], "single");
}

static void testPathHelpers()
{
    using namespace ironman_passport;
    CHECK_STR(withTrailingSlash("C:\\x"), "C:\\x\\");
    CHECK_STR(withTrailingSlash("C:\\x\\"), "C:\\x\\");
    CHECK_STR(withTrailingSlash("C:\\x/"), "C:\\x/");
    CHECK_STR(withTrailingSlash(""), "");
    // widen/narrow are byte-preserving (ASCII content contract).
    CHECK_STR(narrow(widen("ABC-123")), "ABC-123");
    CHECK_STR(narrow(widen("")), "");
}

// ----------------------------------------------------------- quarantine names

// exists() predicate over a fixed list of taken paths (ctx = vector ptr).
static bool takenExists(const std::string& path, void* ctx)
{
    const std::vector<std::string>& taken =
        *static_cast<const std::vector<std::string>*>(ctx);
    for (std::vector<std::string>::const_iterator it = taken.begin();
         it != taken.end(); ++it)
    {
        if (*it == path)
            return true;
    }
    return false;
}

static void testQuarantineNames()
{
    using namespace ironman_passport;

    // Generator: variant 1 has no suffix, N appends -N.
    CHECK_STR(quarantineTargetName("C:\\saves", "Ironman-Faamin", 1),
              "C:\\saves\\_dead_Ironman-Faamin");
    CHECK_STR(quarantineTargetName("C:\\saves", "Ironman-Faamin", 2),
              "C:\\saves\\_dead_Ironman-Faamin-2");
    CHECK_STR(quarantineTargetName("C:\\saves", "Ironman-Faamin", 999),
              "C:\\saves\\_dead_Ironman-Faamin-999");

    // Base name free -> first variant.
    std::vector<std::string> taken;
    CHECK_STR(firstFreeQuarantineTarget("C:\\saves", "Slot", takenExists, &taken, 0),
              "C:\\saves\\_dead_Slot");

    // Base taken -> -2.
    taken.push_back("C:\\saves\\_dead_Slot");
    CHECK_STR(firstFreeQuarantineTarget("C:\\saves", "Slot", takenExists, &taken, 0),
              "C:\\saves\\_dead_Slot-2");

    // 1..999 all taken -> "" and lastTried = the 999th candidate.
    taken.clear();
    for (unsigned v = 1; v <= 999; ++v)
        taken.push_back(quarantineTargetName("C:\\saves", "Slot", v));
    std::string lastTried;
    CHECK_STR(firstFreeQuarantineTarget("C:\\saves", "Slot", takenExists, &taken, &lastTried),
              "");
    CHECK_STR(lastTried, "C:\\saves\\_dead_Slot-999");

    // lastTried is also set on the success path (chose -3).
    taken.clear();
    taken.push_back("C:\\saves\\_dead_Slot");
    taken.push_back("C:\\saves\\_dead_Slot-2");
    lastTried.clear();
    CHECK_STR(firstFreeQuarantineTarget("C:\\saves", "Slot", takenExists, &taken, &lastTried),
              "C:\\saves\\_dead_Slot-3");
    CHECK_STR(lastTried, "C:\\saves\\_dead_Slot-3");
}

// ------------------------------------------------------------------ newgame_mode

static void testNewgameMode()
{
    // Order matters: the module is stateful (like a checkbox session).
    newgame_mode::reset();

    // 1. No BEGIN ever armed: the default request is Ironman ON (v1.0.0
    //    behaviour preserved for every path without a checkbox).
    CHECK_INT(newgame_mode::consumeForMenuNewGame() ? 1 : 0, 1);

    // 2. Unchecked + BEGIN -> vanilla, one-shot.
    newgame_mode::setFromCheckbox(false);
    newgame_mode::armBegin();
    CHECK_INT(newgame_mode::peekRequested() ? 1 : 0, 0); // armed value, not default
    CHECK_INT(newgame_mode::consumeForMenuNewGame() ? 1 : 0, 0);
    CHECK_INT(newgame_mode::consumeForMenuNewGame() ? 1 : 0, 1); // consumed

    // 3. Checked + BEGIN -> ironman.
    newgame_mode::setFromCheckbox(true);
    newgame_mode::armBegin();
    CHECK_INT(newgame_mode::consumeForMenuNewGame() ? 1 : 0, 1);

    // 4. Unchecked but Cancel (no BEGIN): reset() returns to the default.
    newgame_mode::setFromCheckbox(false);
    newgame_mode::reset();
    CHECK_INT(newgame_mode::consumeForMenuNewGame() ? 1 : 0, 1);

    // 5. Unchecked, BEGIN, then the window is re-opened before execute:
    //    reset() clears the stale pending request (fresh default).
    newgame_mode::setFromCheckbox(false);
    newgame_mode::armBegin();
    newgame_mode::reset();
    CHECK_INT(newgame_mode::consumeForMenuNewGame() ? 1 : 0, 1);

    newgame_mode::reset(); // leave clean for any later test run
}

// ------------------------------------------------------------------ main

int main()
{
    testSanitizeLeaderName();
    testFnv1a64();
    testRegistryChecksum();
    testParsing();
    testPathHelpers();
    testQuarantineNames();
    testNewgameMode();

    printf("ironman_tests: %d checks, %d failures\n", s_checks, s_failures);
    return s_failures == 0 ? 0 : 1;
}

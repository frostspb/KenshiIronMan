// Pure ASCII slot-name sanitizing (Step 8.1b extraction): implementation.
// Moved verbatim from ironman_gate.cpp ensureRunSlotNamed (Step 6.2b).

#include "slot_name.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <vector>

namespace slot_name
{
namespace
{

// Transliteration table for Cyrillic -> Latin (Step 6.2b): indices 0..31 =
// U+0410..U+043F style upper A..YA, 32..63 = lower; U+0401/0451 (YO/yo)
// handled inline. Hard sign and soft sign map to "" (dropped).
const char* const k_cyrillicLatin[64] = {
    "A",  "B",  "V",  "G",  "D",  "E",  "Zh", "Z",  "I",  "Y",  "K",  "L",
    "M",  "N",  "O",  "P",  "R",  "S",  "T",  "U",  "F",  "H",  "Ts", "Ch",
    "Sh", "Sch", "",   "Y",  "",   "E",  "Yu", "Ya",
    "a",  "b",  "v",  "g",  "d",  "e",  "zh", "z",  "i",  "y",  "k",  "l",
    "m",  "n",  "o",  "p",  "r",  "s",  "t",  "u",  "f",  "h",  "ts", "ch",
    "sh", "sch", "",   "y",  "",   "e",  "yu", "ya"
};

const size_t c_maxAsciiLength = 24;

} // namespace

std::string sanitizeLeaderName(const std::string& utf8Name)
{
    std::string ascii;

    // 1) UTF-8 -> UTF-16, strict (MB_ERR_INVALID_CHARS): a bad sequence
    //    fails the whole conversion -> empty result, never a half-decode.
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        utf8Name.data(), (int)utf8Name.size(), NULL, 0);
    if (wlen <= 0)
        return ascii;
    std::vector<wchar_t> wide((size_t)wlen);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        utf8Name.data(), (int)utf8Name.size(), &wide[0], wlen);

    // 2) Code point -> Latin. Case follows the input ("Vasya"-style).
    for (int i = 0; i < wlen && ascii.size() < c_maxAsciiLength; ++i)
    {
        const wchar_t c = wide[i];
        const char* t = 0;
        if ((c >= 0x0410 && c <= 0x044F))     // A..ya (no YO)
            t = k_cyrillicLatin[c >= 0x0430 ? c - 0x0430 + 32
                                            : c - 0x0410];
        else if (c == 0x0401) t = "Yo";       // YO
        else if (c == 0x0451) t = "yo";       // yo
        if (t != 0)
        {
            for (const char* p = t; *p != '\0' && ascii.size() < c_maxAsciiLength; ++p)
                ascii.push_back(*p);
            continue;
        }
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
            || (c >= '0' && c <= '9') || c == '_' || c == '-')
            ascii.push_back((char)c);
        else if (c == ' ')
            ascii.push_back('_'); // keep word separation readable
        // everything else (other scripts, punctuation) is dropped
    }
    return ascii;
}

} // namespace slot_name

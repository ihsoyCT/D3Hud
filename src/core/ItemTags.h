// Short texts drawn on item icons, worked out from the item's internal code. Pure logic.
#pragma once

#include <cctype>
#include <cstddef>
#include <cstring>
#include <string>

namespace d3hud {

constexpr size_t kItemTagLen = 8;  // "A5: T16" is the longest

// Horadric Cache (bounty reward bag) -> "A3", "A3: H", "A3: M", "A3: T10": the act, then the difficulty (Hard,
// Expert, Master) or the torment level. Empty when the code is not a bounty bag or names no act.
// Codes seen: HoradricCacheA3, HoradricCacheA3Hard, HoradricCacheA3Expert, BonusAct2BagT10, BonusAct4BagMaster,
// DoubleBountyBagAct1T3 (the double bag is a cache too).
inline std::string HoradricCacheTag(const char* code) {
    if (code == nullptr) return {};
    const std::string c = code;
    const bool bag = c.rfind("HoradricCache", 0) == 0 || c.rfind("BonusAct", 0) == 0 || c.rfind("DoubleBountyBag", 0) == 0;
    if (!bag) return {};
    // the act: "Act<d>" anywhere, else "A<d>" right after "HoradricCache"
    size_t at = c.find("Act");
    size_t digit = std::string::npos;
    if (at != std::string::npos && at + 3 < c.size() && std::isdigit(static_cast<unsigned char>(c[at + 3])))
        digit = at + 3;
    else if (c.rfind("HoradricCache", 0) == 0 && c.size() > 14 && c[13] == 'A' && std::isdigit(static_cast<unsigned char>(c[14])))
        digit = 14;
    if (digit == std::string::npos || c[digit] < '1' || c[digit] > '5') return {};
    std::string out = std::string("A") + c[digit];
    std::string rest = c.substr(digit + 1);
    if (rest.rfind("Bag", 0) == 0) rest.erase(0, 3);
    if (rest == "Hard") return out + ": H";
    if (rest == "Expert") return out + ": E";
    if (rest == "Master") return out + ": M";
    if (rest.rfind("Torment", 0) == 0) rest = "T" + rest.substr(7);
    if (rest.size() >= 2 && rest[0] == 'T' && std::isdigit(static_cast<unsigned char>(rest[1]))) {
        size_t n = 1;
        while (n < rest.size() && std::isdigit(static_cast<unsigned char>(rest[n]))) ++n;
        return out + ": " + rest.substr(0, n);
    }
    return out;
}

}  // namespace d3hud
